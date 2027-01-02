// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/DecoderImpl.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Engine/decode/CodecSource.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/Quantize.h"
#include "Engine/decode/TagBytes.h"

namespace camel::audio {
namespace {

uint32_t codecOf(AudioFormat format) {
    switch (format) {
    case AudioFormat::Flac:
        return CODEC_FLAC;
    case AudioFormat::Alac:
        return CODEC_ALAC;
    case AudioFormat::Wav:
        return CODEC_WAV;
    case AudioFormat::Aiff:
        return CODEC_AIFF;
    case AudioFormat::Mp3:
        return CODEC_MP3;
    case AudioFormat::Dsd:
        return CODEC_DSD;
    case AudioFormat::Dts:
        return CODEC_DTS;
    case AudioFormat::Adpcm:
        return CODEC_ADPCM;
    case AudioFormat::Ape:
        return CODEC_APE;
    case AudioFormat::Aac:
        return CODEC_AAC;
    }
    return 0;
}

struct CloseCodec {
    void operator()(CodecStream* stream) const { codec_close(stream); }
};

class CamelCodec final : public IDecoder {
public:
    CamelCodec(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits, bool scanning = false)
        : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading) {
        const CodecSource source = codecSource(file_, path);
        CodecInfo found{};
        found.struct_size = sizeof found;
        CodecStream* stream = nullptr;
        const char* why = "";
        const int32_t code = codec_open(&source, codecOf(format), &stream, &found, &why);
        stream_.reset(stream);
        checkCodec(code, why);
        float_ = found.encoding == CODEC_FLOAT;
        info_.sampleRate = found.sample_rate;
        info_.channels = found.channels;
        info_.bitsPerSample = float_ ? lossyBits : found.bits_per_sample;
        info_.totalFrames = found.total_frames == UINT64_MAX ? 0 : found.total_frames;
        info_.channelMask = found.channel_mask;
        if (found.has_md5) info_.md5 = std::to_array(found.md5);
        estimate_ = found.estimated_frames;
        if (!info_.totalFrames && format == AudioFormat::Mp3) {
            const auto known = scanning ? std::nullopt : libraryLength(path);
            const auto xing = known ? 0 : xingFrames(path);
            const auto vbri = known || xing ? 0 : vbriSamples(path);
            estimate_ = known  ? known->frames
                        : xing ? uint64_t(xing) * (info_.sampleRate >= 32000 ? 1152 : 576)
                        : vbri ? vbri
                               : headerlessSamples(path);
        }
    }

    const SourceInfo& info() const override { return info_; }
    uint64_t estimatedFrames() const override { return info_.totalFrames ? info_.totalFrames : estimate_; }

    size_t read(int32_t* dst, size_t frames) override {
        size_t got = 0;
        const char* why = "";
        if (!float_) {
            const int32_t code = codec_read(stream_.get(), dst, frames, &got, &why);
            checkCodec(code, why);
            return counted(got, frames);
        }
        samples_.resize(frames * info_.channels);
        got = readFloat(samples_.data(), frames);
        std::transform(samples_.begin(), samples_.begin() + ptrdiff_t(got * info_.channels), dst,
                       [this](float sample) { return quantize(sample, info_.bitsPerSample); });
        return got;
    }

    bool readsFloat() const override { return float_; }
    size_t readFloat(float* dst, size_t frames) override {
        size_t got = 0;
        const char* why = "";
        const int32_t code = codec_read_float(stream_.get(), dst, frames, &got, &why);
        checkCodec(code, why);
        return counted(got, frames);
    }

    void seek(uint64_t frame) override {
        const char* why = "";
        if (codec_seek(stream_.get(), frame, &why) != CODEC_OK)
            throw Error(ErrorCode::SeekFailed, std::string("camel_codecs: ") + why);
        position_ = frame;
    }

    std::vector<uint64_t> damage() const override {
        size_t count = 0;
        if (codec_damage(stream_.get(), nullptr, 0, &count) != CODEC_OK || !count) return {};
        std::vector<uint64_t> damage(count);
        if (codec_damage(stream_.get(), damage.data(), count, &count) != CODEC_OK) return {};
        damage.resize(std::min(count, damage.size()));
        return damage;
    }

private:
    size_t counted(size_t got, size_t asked) {
        position_ += got;
        if (!got && asked && !info_.totalFrames) info_.totalFrames = position_;
        return got;
    }

    platform::FileHandle file_;
    std::unique_ptr<CodecStream, CloseCodec> stream_;
    SourceInfo info_;
    bool float_ = false;
    std::vector<float> samples_;
    uint64_t estimate_ = 0;
    uint64_t position_ = 0;
};

} // namespace

std::optional<AudioFormat> formatByContent(const std::filesystem::path& path) {
    platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::Reading);
    const CodecSource source = codecSource(file, path);
    uint32_t found = 0;
    char why[160] = "";
    const int32_t code = codec_probe(&source, &found, why, sizeof why);
    if (code == CODEC_E_UNSUPPORTED) throw Error(ErrorCode::UnsupportedStream, why);
    checkCodec(code, why);
    for (const AudioFormat format : kAllFormats)
        if (codecOf(format) == found) return format;
    return std::nullopt;
}

namespace {

struct GuardedFile {
    const platform::FileHandle& file;
    const std::function<bool(size_t)>& allowed;
};

int64_t readGuarded(void* context, uint64_t offset, uint8_t* out, size_t len) {
    const auto& guarded = *static_cast<const GuardedFile*>(context);
    if (guarded.allowed && !guarded.allowed(len)) return CODEC_E_IO;
    const auto got = guarded.file.readAt(offset, out, len);
    return got ? int64_t(*got) : CODEC_E_IO;
}

int64_t readMemory(void* context, uint64_t offset, uint8_t* out, size_t len) {
    const auto& file = *static_cast<const std::span<const uint8_t>*>(context);
    if (offset >= file.size()) return 0;
    const auto count = std::min<uint64_t>(len, file.size() - offset);
    std::memcpy(out, file.data() + offset, size_t(count));
    return int64_t(count);
}

std::optional<std::vector<uint8_t>> tagBytes(const CodecSource& source, AudioFormat format, bool pictures) {
    CodecTags* found = nullptr;
    checkCodec(codec_tags(&source, codecOf(format), pictures ? 1 : 0, &found), "the tags could not be read");
    if (!found) return std::nullopt;
    const std::unique_ptr<CodecTags, void (*)(CodecTags*)> held(found, &codec_tags_free);
    size_t size = 0;
    const uint8_t* bytes = codec_tags_bytes(found, &size);
    return std::vector<uint8_t>(bytes, bytes + size);
}

} // namespace

std::optional<std::vector<uint8_t>> tagBytes(const std::filesystem::path& path, AudioFormat format, bool pictures,
                                             const std::function<bool(size_t)>& allowed) {
    platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::Reading);
    GuardedFile guarded{file, allowed};
    return tagBytes(CodecSource{&guarded, codecSource(file, path).size, &readGuarded}, format, pictures);
}

std::optional<std::vector<uint8_t>> tagBytes(std::span<const uint8_t> file, AudioFormat format, bool pictures) {
    return tagBytes(CodecSource{&file, file.size(), &readMemory}, format, pictures);
}

std::unique_ptr<IDecoder> openCamelCodec(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits) {
    return std::make_unique<CamelCodec>(path, format, lossyBits);
}

SourceInfo probeMp3Info(const std::filesystem::path& path, bool& estimated) {
    const CamelCodec decoder(path, AudioFormat::Mp3, 24, true);
    auto info = decoder.info();
    estimated = !info.totalFrames;
    info.totalFrames = decoder.estimatedFrames();
    return info;
}

} // namespace camel::audio
