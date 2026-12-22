// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// AAC through the system's decoder (docs/Task-breakdown.md RC-R20, RC-R21). The packets are read here rather than by
// ExtAudioFile, which drops one it cannot decode without a word.
#include <AudioToolbox/AudioConverter.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "Engine/decode/CodecSource.h"
#include "Engine/decode/DecoderImpl.h"
#include "Engine/decode/Quantize.h"

namespace camel::audio {
namespace {

constexpr uint32_t kPacketFrames = 1024;
constexpr uint32_t kWarmUpPackets = 5; // before a seek's target, for the packets' overlap and the state they share
constexpr size_t kLargestPacket = 8192;

// WAVE's speaker positions for a count of channels, whose bits CoreAudio's channel bitmap shares.
constexpr uint32_t kWaveMasks[] = {0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F};

void require(OSStatus status, const char* what) {
    if (status != noErr) throw Error(ErrorCode::UnsupportedStream, std::string("AudioToolbox: ") + what);
}

// The ES descriptor that AudioToolbox takes an AAC configuration in (ISO/IEC 14496-1, 7.2.6).
std::vector<uint8_t> esDescriptor(std::span<const uint8_t> config) {
    const auto size = uint8_t(config.size());
    std::vector<uint8_t> es{0x03, uint8_t(3 + 2 + 13 + 2 + size + 3), 0, 0, 0, 0x04, uint8_t(13 + 2 + size), 0x40, 0x15};
    es.resize(es.size() + 11); // buffer size and bitrates, unknown
    es.insert(es.end(), {0x05, size});
    es.insert(es.end(), config.begin(), config.end());
    es.insert(es.end(), {0x06, 1, 2});
    return es;
}

class SystemAac final : public IDecoder {
public:
    SystemAac(const std::filesystem::path& path, uint32_t lossyBits)
        : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading), stream_(openPackets(path)) {
        info_.sampleRate = stream_.sample_rate;
        info_.channels = stream_.channels;
        info_.bitsPerSample = lossyBits;
        info_.totalFrames = stream_.total_frames == UINT64_MAX ? 0 : stream_.total_frames;
        openConverter();
    }

    const SourceInfo& info() const override { return info_; }
    uint64_t estimatedFrames() const override { return info_.totalFrames ? info_.totalFrames : stream_.estimated_frames; }

    size_t read(int32_t* dst, size_t frames) override {
        floats_.resize(frames * info_.channels);
        const size_t got = readFloat(floats_.data(), frames);
        for (size_t i = 0, n = got * info_.channels; i < n; i++) dst[i] = quantize(floats_[i], info_.bitsPerSample);
        return got;
    }

    bool readsFloat() const override { return true; }
    size_t readFloat(float* dst, size_t frames) override {
        const size_t wanted = info_.totalFrames ? size_t(std::min<uint64_t>(frames, info_.totalFrames - position_)) : frames;
        size_t done = 0;
        while (done < wanted && (given_ < kPacketFrames || decodeNext())) {
            const size_t taken = std::min<size_t>(wanted - done, kPacketFrames - given_);
            std::copy_n(decoded_.data() + given_ * info_.channels, taken * info_.channels, dst + done * info_.channels);
            given_ += taken;
            done += taken;
        }
        position_ += done;
        if (!done && frames && !info_.totalFrames) info_.totalFrames = position_;
        return done;
    }

    void seek(uint64_t frame) override {
        const uint64_t packet = frame / kPacketFrames;
        if ((info_.totalFrames && frame >= info_.totalFrames) || packet > UINT32_MAX)
            throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        openConverter(); // a reset one keeps the state of its noise, and lands on other samples
        next_ = uint32_t(packet - std::min<uint64_t>(packet, kWarmUpPackets));
        while (next_ <= packet)
            if (!decodeNext()) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        given_ = size_t(frame % kPacketFrames);
        position_ = frame;
    }

    std::vector<uint64_t> damage() const override {
        std::vector<uint64_t> starts;
        for (size_t i = 0; i < damaged_.size(); i++)
            if (!i || damaged_[i] != damaged_[i - 1] + 1) starts.push_back(uint64_t(damaged_[i]) * kPacketFrames);
        return starts;
    }

private:
    struct ClosePackets {
        void operator()(CodecPackets* packets) const { codec_packets_close(packets); }
    };

    CodecPacketsInfo openPackets(const std::filesystem::path& path) {
        const CodecSource source = codecSource(file_, path);
        CodecPacketsInfo found{};
        found.struct_size = sizeof found;
        CodecPackets* packets = nullptr;
        const char* why = "";
        const int32_t code = codec_packets_open(&source, &packets, &found, &why);
        packets_.reset(packets);
        checkCodec(code, why);
        return found;
    }

    void openConverter() {
        if (info_.channels >= std::size(kWaveMasks)) throw Error(ErrorCode::UnsupportedStream, "AudioToolbox: too many channels");
        const UInt32 bytes = sizeof(float) * info_.channels;
        const AudioStreamBasicDescription in{double(info_.sampleRate), kAudioFormatMPEG4AAC, 0, 0, kPacketFrames, 0,
                                             info_.channels, 0, 0};
        const AudioStreamBasicDescription out{double(info_.sampleRate), kAudioFormatLinearPCM,
                                              kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked, bytes, 1, bytes,
                                              info_.channels, 32, 0};
        AudioConverterRef converter = nullptr;
        require(AudioConverterNew(&in, &out, &converter), "no AAC decoder");
        converter_.reset(converter);
        const auto cookie = esDescriptor({stream_.config, stream_.config_size});
        require(AudioConverterSetProperty(converter, kAudioConverterDecompressionMagicCookie, UInt32(cookie.size()), cookie.data()),
                "unsupported AAC stream");
        if (info_.channels > 2) {
            info_.channelMask = kWaveMasks[info_.channels];
            const AudioChannelLayout layout{kAudioChannelLayoutTag_UseChannelBitmap, info_.channelMask, 0, {}};
            require(AudioConverterSetProperty(converter, kAudioConverterOutputChannelLayout, sizeof layout, &layout),
                    "cannot order the channels");
        }
        decoded_.resize(size_t(kPacketFrames) * info_.channels);
    }

    static constexpr OSStatus kNoMoreNow = 1;
    static OSStatus givePacket(AudioConverterRef, UInt32* count, AudioBufferList* data, AudioStreamPacketDescription** packets,
                               void* context) {
        auto& self = *static_cast<SystemAac*>(context);
        if (!self.pending_) {
            *count = 0;
            return kNoMoreNow;
        }
        *count = 1;
        data->mBuffers[0] = {self.info_.channels, self.pending_, self.packet_.data()};
        self.description_ = {0, 0, self.pending_};
        if (packets) *packets = &self.description_;
        self.pending_ = 0;
        return noErr;
    }

    bool decode(UInt32 size) {
        pending_ = size;
        UInt32 frames = kPacketFrames;
        AudioBufferList out{1, {{info_.channels, UInt32(decoded_.size() * sizeof(float)), decoded_.data()}}};
        const OSStatus status = AudioConverterFillComplexBuffer(converter_.get(), givePacket, this, &frames, &out, nullptr);
        return (status == noErr || status == kNoMoreNow) && frames == kPacketFrames;
    }

    // Decodes the next packet into `decoded_`: one that cannot be decoded is silence, so what follows keeps its place.
    bool decodeNext() {
        size_t size = 0;
        const char* why = "";
        const int32_t code = codec_packets_read(packets_.get(), next_, packet_.data(), packet_.size(), &size, &why);
        // A file cut short is an error, as in the set's other formats, not silence to the length it declares.
        if (code != CODEC_E_CORRUPT || why == std::string_view("the file ends early")) checkCodec(code, why);
        if (code == CODEC_OK && !size) return false;
        if (code != CODEC_OK || !decode(UInt32(size))) {
            AudioConverterReset(converter_.get());
            std::ranges::fill(decoded_, 0.0f);
            if (const auto at = std::ranges::lower_bound(damaged_, next_); at == damaged_.end() || *at != next_)
                damaged_.insert(at, next_);
        }
        next_++;
        given_ = 0;
        return true;
    }

    platform::FileHandle file_; // the packets are read from it
    std::unique_ptr<CodecPackets, ClosePackets> packets_;
    CodecPacketsInfo stream_;
    std::unique_ptr<OpaqueAudioConverter, decltype(&AudioConverterDispose)> converter_{nullptr, AudioConverterDispose};
    SourceInfo info_;
    std::array<uint8_t, kLargestPacket> packet_{};
    AudioStreamPacketDescription description_{};
    UInt32 pending_ = 0; // bytes of `packet_` the converter has not taken
    std::vector<float> decoded_;
    std::vector<float> floats_;
    size_t given_ = kPacketFrames; // of `decoded_`
    uint64_t position_ = 0;
    uint32_t next_ = 0;
    std::vector<uint32_t> damaged_; // packets, rising
};

} // namespace

std::unique_ptr<IDecoder> openSystemAac(const std::filesystem::path& path, uint32_t lossyBits) {
    return std::make_unique<SystemAac>(path, lossyBits);
}

} // namespace camel::audio
