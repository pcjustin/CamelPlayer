// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <AudioToolbox/AudioConverter.h>
#include <AudioToolbox/AudioFileStream.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "Engine/decode/CodecSource.h"
#include "Engine/decode/DecoderImpl.h"
#include "Engine/decode/Quantize.h"

namespace camel::audio {
namespace {

constexpr uint32_t kWarmUpPackets = 5;
constexpr uint32_t kHeWarmUpPackets = 20'000;
constexpr uint32_t kHeDelay = 962;
constexpr uint32_t kHighestHeCoreRate = 24'000;
constexpr uint32_t kOpeningPackets = 64;
constexpr size_t kLargestPacket = 8192;

constexpr uint32_t kWaveMasks[] = {0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F};

void require(OSStatus status, const char* what) {
    if (status != noErr) throw Error(ErrorCode::UnsupportedStream, std::string("AudioToolbox: ") + what);
}

std::vector<uint8_t> esDescriptor(std::span<const uint8_t> config) {
    const auto size = uint8_t(config.size());
    std::vector<uint8_t> es{0x03, uint8_t(3 + 2 + 13 + 2 + size + 3), 0, 0, 0, 0x04, uint8_t(13 + 2 + size), 0x40, 0x15};
    es.resize(es.size() + 11);
    es.insert(es.end(), {0x05, size});
    es.insert(es.end(), config.begin(), config.end());
    es.insert(es.end(), {0x06, 1, 2});
    return es;
}

bool adtsRateIsEscaped(std::span<const uint8_t> config) {
    return ((config[0] & 7) << 1 | config[1] >> 7) == 15;
}

struct HeAac {
    AudioStreamBasicDescription format{};
    std::vector<uint8_t> cookie;
};

std::vector<uint8_t> adtsFrame(std::span<const uint8_t> config, std::span<const uint8_t> packet) {
    const auto rate = uint8_t((config[0] & 7) << 1 | config[1] >> 7);
    const auto channels = uint8_t(config[1] >> 3 & 15);
    const size_t size = packet.size() + 7;
    std::vector<uint8_t> frame{0xFF,
                               0xF1,
                               uint8_t(1 << 6 | rate << 2 | channels >> 2),
                               uint8_t((channels & 3) << 6 | size >> 11),
                               uint8_t(size >> 3),
                               uint8_t((size & 7) << 5 | 0x1F),
                               0xFC};
    frame.insert(frame.end(), packet.begin(), packet.end());
    return frame;
}

template <class T> std::vector<T> propertyOf(AudioFileStreamID stream, AudioFileStreamPropertyID id) {
    UInt32 size = 0;
    if (AudioFileStreamGetPropertyInfo(stream, id, &size, nullptr) != noErr) return {};
    std::vector<T> values(size / sizeof(T));
    if (AudioFileStreamGetProperty(stream, id, &size, values.data()) != noErr) return {};
    return values;
}

std::optional<HeAac> heAacIn(std::span<const uint8_t> config, std::span<const uint8_t> packet) {
    HeAac found;
    const auto onProperty = [](void* context, AudioFileStreamID stream, AudioFileStreamPropertyID id,
                               AudioFileStreamPropertyFlags*) {
        auto& he = *static_cast<HeAac*>(context);
        if (id == kAudioFileStreamProperty_MagicCookieData) he.cookie = propertyOf<uint8_t>(stream, id);
        if (id != kAudioFileStreamProperty_FormatList) return;
        if (const auto formats = propertyOf<AudioFormatListItem>(stream, id); !formats.empty()) he.format = formats[0].mASBD;
    };
    const auto onPackets = [](void*, UInt32, UInt32, const void*, AudioStreamPacketDescription*) {};
    AudioFileStreamID stream = nullptr;
    if (AudioFileStreamOpen(&found, onProperty, onPackets, kAudioFileAAC_ADTSType, &stream) != noErr) return std::nullopt;
    const auto frame = adtsFrame(config, packet);
    for (int twice = 0; twice < 2; twice++) AudioFileStreamParseBytes(stream, UInt32(frame.size()), frame.data(), 0);
    AudioFileStreamClose(stream);
    const auto kind = found.format.mFormatID;
    if ((kind != kAudioFormatMPEG4AAC_HE && kind != kAudioFormatMPEG4AAC_HE_V2) || found.cookie.empty()) return std::nullopt;
    return found;
}

class SystemAac final : public IDecoder {
public:
    SystemAac(const std::filesystem::path& path, uint32_t lossyBits)
        : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading), stream_(openPackets(path)) {
        if (const auto he = findHeAac()) {
            format_ = he->format;
            cookie_ = he->cookie;
            delay_ = kHeDelay;
            warmUpPackets_ = kHeWarmUpPackets;
        }
        info_.sampleRate = uint32_t(format_.mSampleRate);
        info_.channels = format_.mChannelsPerFrame;
        info_.bitsPerSample = lossyBits;
        info_.totalFrames = stream_.total_frames == UINT64_MAX ? 0 : stream_.total_frames * rateFactor();
        openConverter();
    }

    const SourceInfo& info() const override { return info_; }
    uint64_t estimatedFrames() const override {
        return info_.totalFrames ? info_.totalFrames : stream_.estimated_frames * rateFactor();
    }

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
        while (done < wanted && (given_ < ready_ || decodeNext())) {
            const size_t taken = std::min<size_t>(wanted - done, ready_ - given_);
            std::copy_n(decoded_.data() + given_ * info_.channels, taken * info_.channels, dst + done * info_.channels);
            given_ += taken;
            done += taken;
        }
        position_ += done;
        if (!done && frames && !info_.totalFrames) info_.totalFrames = position_;
        return done;
    }

    void seek(uint64_t frame) override {
        const uint64_t packet = (frame + delay_) / packetFrames();
        if ((info_.totalFrames && frame >= info_.totalFrames) || packet > UINT32_MAX)
            throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        openConverter();
        ended_ = false;
        next_ = uint32_t(packet - std::min<uint64_t>(packet, warmUpPackets_));
        while (next_ <= packet)
            if (!decodeNext()) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        given_ = size_t(packet ? (frame + delay_) % packetFrames() : frame);
        position_ = frame;
    }

    std::vector<uint64_t> damage() const override {
        std::vector<uint64_t> starts;
        for (size_t i = 0; i < damaged_.size(); i++)
            if (!i || damaged_[i] != damaged_[i - 1] + 1) starts.push_back(uint64_t(damaged_[i]) * packetFrames());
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

    uint32_t packetFrames() const { return format_.mFramesPerPacket; }
    uint32_t rateFactor() const { return info_.sampleRate / stream_.sample_rate; }
    size_t beforeTheStart() const { return next_ ? 0 : delay_; }

    std::optional<HeAac> findHeAac() {
        const std::span<const uint8_t> config(stream_.config, stream_.config_size);
        if (stream_.sample_rate > kHighestHeCoreRate || config.size() < 2 || adtsRateIsEscaped(config)) return std::nullopt;
        for (uint32_t index = 0; index < kOpeningPackets; index++) {
            size_t size = 0;
            const char* why = "";
            const int32_t code = codec_packets_read(packets_.get(), index, packet_.data(), packet_.size(), &size, &why);
            if (code == CODEC_OK && !size) break;
            if (code != CODEC_OK) continue;
            if (auto he = heAacIn(config, {packet_.data(), size})) return he;
        }
        return std::nullopt;
    }

    void openConverter() {
        if (info_.channels >= std::size(kWaveMasks)) throw Error(ErrorCode::UnsupportedStream, "AudioToolbox: too many channels");
        const UInt32 bytes = sizeof(float) * info_.channels;
        const AudioStreamBasicDescription out{double(info_.sampleRate),
                                              kAudioFormatLinearPCM,
                                              kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                              bytes,
                                              1,
                                              bytes,
                                              info_.channels,
                                              32,
                                              0};
        AudioConverterRef converter = nullptr;
        require(AudioConverterNew(&format_, &out, &converter), "no AAC decoder");
        converter_.reset(converter);
        require(
            AudioConverterSetProperty(converter, kAudioConverterDecompressionMagicCookie, UInt32(cookie_.size()), cookie_.data()),
            "unsupported AAC stream");
        if (info_.channels > 2) {
            info_.channelMask = kWaveMasks[info_.channels];
            const AudioChannelLayout layout{kAudioChannelLayoutTag_UseChannelBitmap, info_.channelMask, 0, {}};
            require(AudioConverterSetProperty(converter, kAudioConverterOutputChannelLayout, sizeof layout, &layout),
                    "cannot order the channels");
        }
        decoded_.resize(size_t(packetFrames()) * info_.channels);
        fresh_ = true;
    }

    static constexpr OSStatus kNoMoreNow = 1;
    static OSStatus givePacket(AudioConverterRef, UInt32* count, AudioBufferList* data, AudioStreamPacketDescription** packets,
                               void* context) {
        auto& self = *static_cast<SystemAac*>(context);
        if (!self.pending_) {
            *count = 0;
            return self.ended_ ? noErr : kNoMoreNow;
        }
        *count = 1;
        data->mBuffers[0] = {self.format_.mChannelsPerFrame, self.pending_, self.packet_.data()};
        self.description_ = {0, 0, self.pending_};
        if (packets) *packets = &self.description_;
        self.pending_ = 0;
        return noErr;
    }

    UInt32 convert(size_t from, size_t frames) {
        auto got = UInt32(frames);
        AudioBufferList out{
            1, {{info_.channels, UInt32(frames * info_.channels * sizeof(float)), decoded_.data() + from * info_.channels}}};
        const OSStatus status = AudioConverterFillComplexBuffer(converter_.get(), givePacket, this, &got, &out, nullptr);
        return status == noErr || status == kNoMoreNow ? got : 0;
    }

    bool decode(UInt32 size) {
        const size_t missing = fresh_ ? delay_ : 0;
        const size_t from = missing - std::min(missing, beforeTheStart());
        std::fill_n(decoded_.begin(), from * info_.channels, 0.0f);
        pending_ = size;
        fresh_ = false;
        return convert(from, packetFrames() - missing) == packetFrames() - missing;
    }

    bool decodeTail() {
        if (ended_ || !delay_) return false;
        ended_ = true;
        ready_ = delay_;
        std::ranges::fill(decoded_, 0.0f);
        if (!fresh_) convert(0, delay_);
        next_++;
        given_ = 0;
        return true;
    }

    bool decodeNext() {
        size_t size = 0;
        const char* why = "";
        const int32_t code = codec_packets_read(packets_.get(), next_, packet_.data(), packet_.size(), &size, &why);
        if (code != CODEC_E_CORRUPT || why == std::string_view("the file ends early")) checkCodec(code, why);
        if (code == CODEC_OK && !size) return decodeTail();
        if (code != CODEC_OK || !decode(UInt32(size))) {
            AudioConverterReset(converter_.get());
            fresh_ = true;
            std::ranges::fill(decoded_, 0.0f);
            if (const auto at = std::ranges::lower_bound(damaged_, next_); at == damaged_.end() || *at != next_)
                damaged_.insert(at, next_);
        }
        ready_ = packetFrames() - beforeTheStart();
        next_++;
        given_ = 0;
        return true;
    }

    platform::FileHandle file_;
    std::unique_ptr<CodecPackets, ClosePackets> packets_;
    CodecPacketsInfo stream_;
    AudioStreamBasicDescription format_{double(stream_.sample_rate), kAudioFormatMPEG4AAC, 0, 0, 1024, 0, stream_.channels, 0, 0};
    std::vector<uint8_t> cookie_ = esDescriptor({stream_.config, stream_.config_size});
    uint32_t delay_ = 0;
    uint32_t warmUpPackets_ = kWarmUpPackets;
    std::unique_ptr<OpaqueAudioConverter, decltype(&AudioConverterDispose)> converter_{nullptr, AudioConverterDispose};
    SourceInfo info_;
    std::array<uint8_t, kLargestPacket> packet_{};
    AudioStreamPacketDescription description_{};
    UInt32 pending_ = 0;
    std::vector<float> decoded_;
    std::vector<float> floats_;
    size_t ready_ = 0;
    size_t given_ = 0;
    bool fresh_ = true;
    bool ended_ = false;
    uint64_t position_ = 0;
    uint32_t next_ = 0;
    std::vector<uint32_t> damaged_;
};

} // namespace

std::unique_ptr<IDecoder> openSystemAac(const std::filesystem::path& path, uint32_t lossyBits) {
    return std::make_unique<SystemAac>(path, lossyBits);
}

} // namespace camel::audio
