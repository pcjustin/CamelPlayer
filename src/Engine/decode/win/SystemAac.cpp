// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <wil/com.h>
#include <wmcodecdsp.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

#include "Engine/decode/CodecSource.h"
#include "Engine/decode/DecoderImpl.h"
#include "Engine/decode/Quantize.h"

namespace camel::audio {
namespace {

constexpr uint32_t kPacketFrames = 1024;
constexpr uint32_t kWarmUpPackets = 2;
constexpr uint32_t kHeWarmUpPackets = 64;
constexpr uint32_t kHeDelay = 962;
constexpr uint32_t kOpeningPackets = 64;
constexpr size_t kLargestPacket = 8192;

void require(HRESULT result, ErrorCode kind, const char* what) {
    if (SUCCEEDED(result)) return;
    std::array<char, 16> code{};
    snprintf(code.data(), code.size(), " (0x%08lX)", static_cast<unsigned long>(result));
    throw Error(kind, std::string("Media Foundation: ") + what + code.data());
}

class MediaFoundation {
public:
    static const MediaFoundation& get() {
        static const MediaFoundation loaded;
        return loaded;
    }

    wil::com_ptr<IMFMediaType> mediaType() const {
        wil::com_ptr<IMFMediaType> type;
        require(createType_(&type), ErrorCode::UnsupportedStream, "no media type");
        return type;
    }

    wil::com_ptr<IMFSample> sample(DWORD bytes) const {
        wil::com_ptr<IMFMediaBuffer> buffer;
        wil::com_ptr<IMFSample> sample;
        require(createBuffer_(bytes, &buffer), ErrorCode::DecodeFailed, "no buffer");
        require(createSample_(&sample), ErrorCode::DecodeFailed, "no sample");
        require(sample->AddBuffer(buffer.get()), ErrorCode::DecodeFailed, "no buffer in the sample");
        return sample;
    }

private:
    MediaFoundation() {
        const HMODULE library = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) throw Error(ErrorCode::UnsupportedStream, "Windows' media features, which decode AAC, are not installed");
        createType_ = function<decltype(createType_)>(library, "MFCreateMediaType");
        createSample_ = function<decltype(createSample_)>(library, "MFCreateSample");
        createBuffer_ = function<decltype(createBuffer_)>(library, "MFCreateMemoryBuffer");
        CO_MTA_USAGE_COOKIE kept{};
        require(CoIncrementMTAUsage(&kept), ErrorCode::UnsupportedStream, "no COM");
    }

    template <typename Function> static Function function(HMODULE library, const char* name) {
        const auto found = GetProcAddress(library, name);
        if (!found) throw Error(ErrorCode::UnsupportedStream, std::string("Media Foundation has no ") + name);
        return reinterpret_cast<Function>(found);
    }

    decltype(&MFCreateMediaType) createType_ = nullptr;
    decltype(&MFCreateSample) createSample_ = nullptr;
    decltype(&MFCreateMemoryBuffer) createBuffer_ = nullptr;
};

class AacTransform {
public:
    AacTransform(const CodecPacketsInfo& stream, std::span<const uint8_t> firstPacket) {
        const auto& media = MediaFoundation::get();
        require(CoCreateInstance(__uuidof(CMSAACDecMFT), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform_)),
                ErrorCode::UnsupportedStream, "no AAC decoder");
        const auto input = media.mediaType();
        HEAACWAVEINFO wave{};
        wave.wAudioProfileLevelIndication = 0xFE;
        std::vector<uint8_t> description(sizeof wave - sizeof wave.wfx);
        std::memcpy(description.data(), &wave.wPayloadType, description.size());
        description.insert(description.end(), stream.config, stream.config + stream.config_size);
        input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        input->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        input->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, stream.sample_rate);
        input->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, stream.channels);
        input->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        input->SetBlob(MF_MT_USER_DATA, description.data(), UINT32(description.size()));
        require(transform_->SetInputType(0, input.get(), 0), ErrorCode::UnsupportedStream, "unsupported AAC stream");
        chooseOutput();
        settleOutput(firstPacket);
        if (sampleRate_ % stream.sample_rate != 0)
            throw Error(ErrorCode::UnsupportedStream, "Media Foundation: another sample rate");
    }

    uint32_t channelMask() const { return channelMask_; }
    uint32_t channels() const { return channels_; }
    uint32_t sampleRate() const { return sampleRate_; }

    void decode(std::span<const uint8_t> packet, std::vector<float>& out) {
        give(packet);
        collect(out);
    }

    void drain(std::vector<float>& out) {
        require(transform_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0), ErrorCode::DecodeFailed, "cannot drain");
        collect(out);
    }

    void flush() { require(transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0), ErrorCode::SeekFailed, "cannot flush"); }

private:
    void give(std::span<const uint8_t> packet) {
        const auto sample = MediaFoundation::get().sample(DWORD(packet.size()));
        wil::com_ptr<IMFMediaBuffer> buffer;
        BYTE* bytes = nullptr;
        require(sample->GetBufferByIndex(0, &buffer), ErrorCode::DecodeFailed, "no buffer");
        require(buffer->Lock(&bytes, nullptr, nullptr), ErrorCode::DecodeFailed, "no buffer");
        std::memcpy(bytes, packet.data(), packet.size());
        buffer->Unlock();
        buffer->SetCurrentLength(DWORD(packet.size()));
        require(transform_->ProcessInput(0, sample.get(), 0), ErrorCode::DecodeFailed, "damaged AAC");
    }

    HRESULT produce() {
        outputBuffer_->SetCurrentLength(0);
        MFT_OUTPUT_DATA_BUFFER data{0, output_.get(), 0, nullptr};
        DWORD status = 0;
        const HRESULT result = transform_->ProcessOutput(0, 1, &data, &status);
        wil::com_ptr<IMFCollection> events;
        events.attach(data.pEvents);
        return result;
    }

    void settleOutput(std::span<const uint8_t> firstPacket) {
        give(firstPacket);
        for (;;) {
            const HRESULT result = produce();
            if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
            if (result == MF_E_TRANSFORM_STREAM_CHANGE)
                chooseOutput();
            else
                require(result, ErrorCode::DecodeFailed, "damaged AAC");
        }
        flush();
    }

    void chooseOutput() {
        wil::com_ptr<IMFMediaType> type;
        DWORD index = 0;
        for (GUID kind{}; kind != MFAudioFormat_Float; type->GetGUID(MF_MT_SUBTYPE, &kind))
            require(transform_->GetOutputAvailableType(0, index++, type.put()), ErrorCode::UnsupportedStream, "no float output");
        require(transform_->SetOutputType(0, type.get(), 0), ErrorCode::UnsupportedStream, "no float output");
        type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels_);
        type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate_);
        channelMask_ = 0;
        type->GetUINT32(MF_MT_AUDIO_CHANNEL_MASK, &channelMask_);
        MFT_OUTPUT_STREAM_INFO info{};
        require(transform_->GetOutputStreamInfo(0, &info), ErrorCode::UnsupportedStream, "no output");
        output_ = MediaFoundation::get().sample(info.cbSize);
        require(output_->GetBufferByIndex(0, &outputBuffer_), ErrorCode::UnsupportedStream, "no output");
    }

    void collect(std::vector<float>& out) {
        for (;;) {
            const HRESULT result = produce();
            if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
            require(result, ErrorCode::DecodeFailed, "damaged AAC");
            BYTE* bytes = nullptr;
            DWORD size = 0;
            require(outputBuffer_->Lock(&bytes, nullptr, &size), ErrorCode::DecodeFailed, "no output");
            const size_t had = out.size();
            out.resize(had + size / sizeof(float));
            std::memcpy(out.data() + had, bytes, (out.size() - had) * sizeof(float));
            outputBuffer_->Unlock();
        }
    }

    wil::com_ptr<IMFTransform> transform_;
    wil::com_ptr<IMFSample> output_;
    wil::com_ptr<IMFMediaBuffer> outputBuffer_;
    UINT32 channels_ = 0;
    UINT32 sampleRate_ = 0;
    UINT32 channelMask_ = 0;
};

std::optional<AacTransform> transformThatDecodes(const CodecPacketsInfo& stream, std::span<const uint8_t> packet) {
    try {
        AacTransform transform(stream, packet);
        std::vector<float> decoded;
        transform.decode(packet, decoded);
        transform.drain(decoded);
        if (decoded.empty()) return std::nullopt;
        transform.flush();
        return transform;
    } catch (const Error& error) {
        if (error.code() != ErrorCode::DecodeFailed) throw;
        return std::nullopt;
    }
}

struct ClosePackets {
    void operator()(CodecPackets* packets) const { codec_packets_close(packets); }
};

class SystemAac final : public IDecoder {
public:
    SystemAac(const std::filesystem::path& path, uint32_t lossyBits)
        : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading), stream_(openPackets(path)) {
        openTransform();
        info_.sampleRate = transform_ ? transform_->sampleRate() : stream_.sample_rate;
        info_.channels = transform_ ? transform_->channels() : stream_.channels;
        if (rateFactor() > 1) {
            delay_ = kHeDelay;
            late_ = delay_;
            warmUpPackets_ = kHeWarmUpPackets;
        }
        info_.bitsPerSample = lossyBits;
        info_.totalFrames = stream_.total_frames == UINT64_MAX ? 0 : stream_.total_frames * rateFactor();
        if (transform_ && info_.channels > 2) info_.channelMask = transform_->channelMask();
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
        while (done < wanted && (ready() || decodeNext())) {
            const size_t taken = std::min(wanted - done, ready());
            std::copy_n(decoded_.data() + given_ * info_.channels, taken * info_.channels, dst + done * info_.channels);
            given_ += taken;
            done += taken;
        }
        position_ += done;
        if (!done && frames && !info_.totalFrames) info_.totalFrames = position_;
        return done;
    }

    void seek(uint64_t frame) override {
        if (info_.totalFrames && frame >= info_.totalFrames) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        const uint64_t packetFrames = uint64_t(kPacketFrames) * rateFactor();
        const uint64_t packet = frame / packetFrames;
        const uint64_t first = packet - std::min<uint64_t>(packet, warmUpPackets_);
        if (packet > UINT32_MAX) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        if (transform_) transform_->flush();
        fresh_ = true;
        late_ = delay_;
        decoded_.clear();
        given_ = 0;
        ended_ = false;
        next_ = uint32_t(first);
        for (uint64_t left = frame - first * packetFrames;;) {
            const size_t passed = size_t(std::min<uint64_t>(left, ready()));
            given_ += passed;
            left -= passed;
            if (!left && ready()) break;
            if (!decodeNext()) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        }
        position_ = frame;
    }

    std::vector<uint64_t> damage() const override {
        std::vector<uint64_t> starts;
        for (const uint32_t packet : damaged_)
            if (!packet || !damaged_.contains(packet - 1)) starts.push_back(uint64_t(packet) * kPacketFrames * rateFactor());
        return starts;
    }

private:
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

    uint32_t rateFactor() const { return info_.sampleRate / stream_.sample_rate; }
    size_t ready() const { return decoded_.size() / info_.channels - given_; }

    std::optional<std::span<const uint8_t>> readPacket(uint32_t index) {
        size_t size = 0;
        const char* why = "";
        const int32_t code = codec_packets_read(packets_.get(), index, packet_.data(), packet_.size(), &size, &why);
        if (code == CODEC_E_CORRUPT && why != std::string_view("the file ends early")) return std::nullopt;
        checkCodec(code, why);
        return std::span<const uint8_t>(packet_.data(), size);
    }

    void openTransform() {
        for (uint32_t index = 0; index < kOpeningPackets && !transform_; index++) {
            const auto packet = readPacket(index);
            if (packet && packet->empty()) return;
            if (packet) openTransformOn(*packet);
        }
    }

    void openTransformOn(std::span<const uint8_t> packet) {
        transform_ = transformThatDecodes(stream_, packet);
        if (transform_) opening_.assign(packet.begin(), packet.end());
    }

    bool opensLate(std::span<const uint8_t> packet) {
        openTransformOn(packet);
        if (transform_ && (transform_->channels() != info_.channels || transform_->sampleRate() != info_.sampleRate))
            transform_.reset();
        return transform_.has_value();
    }

    bool decodes(std::span<const uint8_t> packet) {
        if (!transform_) return opensLate(packet);
        if (std::ranges::equal(packet, silent_)) return true;
        if (!checker_) checker_.emplace(stream_, opening_);
        checked_.clear();
        try {
            checker_->decode(packet, checked_);
            checker_->drain(checked_);
            checker_->flush();
        } catch (const Error&) {
            checker_.reset();
            return false;
        }
        if (std::ranges::any_of(checked_, [](float sample) { return sample != 0.0F; })) return true;
        if (!transformThatDecodes(stream_, packet)) return false;
        silent_.assign(packet.begin(), packet.end());
        return true;
    }

    bool decodeNext() {
        if (ended_) return false;
        decoded_.clear();
        given_ = 0;
        const auto packet = readPacket(next_);
        if (packet && packet->empty()) {
            endStretch();
            ended_ = true;
            return true;
        }
        if (packet && decodes(*packet) && transform_) {
            transform_->decode(*packet, decoded_);
            fresh_ = false;
            given_ = std::min(late_, ready());
            late_ -= given_;
        } else {
            endStretch();
            decoded_.resize(decoded_.size() + size_t(kPacketFrames) * rateFactor() * info_.channels);
            damaged_.insert(next_);
        }
        next_++;
        return true;
    }

    void endStretch() {
        if (!transform_ || fresh_) return;
        if (delay_) transform_->decode(opening_, decoded_);
        transform_->drain(decoded_);
        if (delay_) {
            given_ = std::min(late_, ready());
            decoded_.resize(decoded_.size() - size_t(kPacketFrames * rateFactor() - delay_) * info_.channels);
        }
        transform_->flush();
        fresh_ = true;
        late_ = delay_;
    }

    platform::FileHandle file_;
    std::array<uint8_t, kLargestPacket> packet_{};
    std::unique_ptr<CodecPackets, ClosePackets> packets_;
    CodecPacketsInfo stream_;
    uint32_t delay_ = 0;
    uint32_t warmUpPackets_ = kWarmUpPackets;
    std::vector<uint8_t> opening_;
    std::optional<AacTransform> transform_;
    std::optional<AacTransform> checker_;
    std::vector<float> checked_;
    std::vector<uint8_t> silent_;
    std::set<uint32_t> damaged_;
    SourceInfo info_;
    std::vector<float> decoded_;
    std::vector<float> floats_;
    size_t given_ = 0;
    size_t late_ = 0;
    uint64_t position_ = 0;
    uint32_t next_ = 0;
    bool fresh_ = true;
    bool ended_ = false;
};

} // namespace

std::unique_ptr<IDecoder> openSystemAac(const std::filesystem::path& path, uint32_t lossyBits) {
    return std::make_unique<SystemAac>(path, lossyBits);
}

} // namespace camel::audio
