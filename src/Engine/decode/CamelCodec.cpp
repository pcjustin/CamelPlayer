// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// CamelPlayer's own decoders (rust/camel_codecs, docs/Plan.md §3.1, Rust codec set), which seek exactly, trim encoder
// delay and give exact lengths themselves.
#include "Engine/decode/DecoderImpl.h"

#include <codecs_abi.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/decode/Quantize.h"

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
    case AudioFormat::Aac:
        return CODEC_AAC;
    }
    return 0;
}

void check(int32_t code, const char* why) {
    if (code == CODEC_OK) return;
    const auto kind = code == CODEC_E_IO            ? ErrorCode::FileOpen
                      : code == CODEC_E_UNSUPPORTED ? ErrorCode::UnsupportedStream
                      : code == CODEC_E_PAST_END    ? ErrorCode::SeekFailed
                                                    : ErrorCode::DecodeFailed;
    throw Error(kind, std::string("camel_codecs: ") + why);
}

int64_t readAt(void* context, uint64_t offset, uint8_t* out, size_t len) {
    const auto got = static_cast<const platform::FileHandle*>(context)->readAt(offset, out, len);
    return got ? int64_t(*got) : CODEC_E_IO;
}

CodecSource sourceOf(platform::FileHandle& file, const std::filesystem::path& path) {
    const auto size = file.size();
    if (!size) throw Error(ErrorCode::FileOpen, "cannot open " + utf8Of(path));
    return {&file, *size, &readAt};
}

struct CloseCodec {
    void operator()(CodecStream* stream) const { codec_close(stream); }
};

class CamelCodec final : public IDecoder {
public:
    CamelCodec(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits)
        : file_(platform::pathOfAnyLength(path), platform::OpenFor::Reading) {
        const CodecSource source = sourceOf(file_, path);
        CodecInfo found{};
        found.struct_size = sizeof found;
        CodecStream* stream = nullptr;
        const char* why = "";
        const int32_t code = codec_open(&source, codecOf(format), &stream, &found, &why);
        stream_.reset(stream);
        check(code, why);
        float_ = found.encoding == CODEC_FLOAT;
        info_.sampleRate = found.sample_rate;
        info_.channels = found.channels;
        info_.bitsPerSample = float_ ? lossyBits : found.bits_per_sample;
        info_.totalFrames = found.total_frames == UINT64_MAX ? 0 : found.total_frames;
        info_.channelMask = found.channel_mask;
        if (found.has_md5) info_.md5 = std::to_array(found.md5);
        // An MP3 whose length is not exact is measured as it plays: estimated until then by its Xing table, read with its
        // start, else from windows read across it.
        if (!info_.totalFrames && format == AudioFormat::Mp3) {
            const auto xing = xingToc(path);
            estimate_ = xing ? uint64_t(xing->frames) * (info_.sampleRate >= 32000 ? 1152 : 576) : headerlessSamples(path);
        }
    }

    const SourceInfo& info() const override { return info_; }
    uint64_t estimatedFrames() const override { return info_.totalFrames ? info_.totalFrames : estimate_; }

    size_t read(int32_t* dst, size_t frames) override {
        size_t got = 0;
        const char* why = "";
        if (!float_) {
            check(codec_read(stream_.get(), dst, frames, &got, &why), why);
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
        check(codec_read_float(stream_.get(), dst, frames, &got, &why), why);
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

    platform::FileHandle file_; // the stream reads it until it closes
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
    const CodecSource source = sourceOf(file, path);
    uint32_t found = 0;
    char why[160] = "";
    const int32_t code = codec_probe(&source, &found, why, sizeof why);
    if (code == CODEC_E_UNSUPPORTED) throw Error(ErrorCode::UnsupportedStream, why);
    check(code, why);
    for (const AudioFormat format : kAllFormats)
        if (codecOf(format) == found) return format;
    return std::nullopt;
}

std::unique_ptr<IDecoder> openCamelCodec(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits) {
    return std::make_unique<CamelCodec>(path, format, lossyBits);
}

} // namespace camel::audio
