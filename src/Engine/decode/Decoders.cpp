// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/DecoderImpl.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <vector>

#include "Common/DecoderRegistry.h"
#include "Common/TrackPart.h"

#include "Engine/decode/FlacStreamInfo.h"
#include "Engine/decode/FormatProbe.h"
#include "Engine/verify/FlacMd5.h"

namespace camel::audio {

namespace {

// Gives every decoder the same STREAMINFO MD5 (from our own parser), so the engine and reports
// do not depend on which decoder happens to expose it. The stream ends at STREAMINFO's count: bytes after the last frame
// are not read.
class WithStreamInfo final : public IDecoder {
public:
    WithStreamInfo(std::unique_ptr<IDecoder> inner, const SourceInfo& parsed) : inner_(std::move(inner)), info_(inner_->info()) {
        info_.md5 = parsed.md5;
        if (!info_.totalFrames) info_.totalFrames = parsed.totalFrames;
        if (info_.md5) md5_ = std::make_unique<FlacMd5>(info_.bitsPerSample);
    }
    const SourceInfo& info() const override { return info_; }
    size_t read(int32_t* dst, size_t frames) override {
        if (!frames || ended_) return 0;
        if (info_.totalFrames) frames = size_t(std::min<uint64_t>(frames, info_.totalFrames - position_));
        const size_t got = frames ? inner_->read(dst, frames) : 0;
        position_ += got;
        if (info_.totalFrames && !got && position_ != info_.totalFrames)
            throw Error(ErrorCode::DecodeFailed, std::string(kFlacCutShort));
        if (got) {
            if (md5_) md5_->update(dst, got * info_.channels);
        } else {
            ended_ = true;
            // Damage played as silence fails the checksum as the Engine knows; the track still plays on.
            if (md5_ && info_.md5 && md5_->finish() != *info_.md5 && inner_->damage().empty())
                throw Error(ErrorCode::DecodeFailed, std::string(kFlacMd5Mismatch));
        }
        return got;
    }
    void seek(uint64_t frame) override {
        if (info_.totalFrames && frame >= info_.totalFrames) throw Error(ErrorCode::SeekFailed, "seek target is past FLAC end");
        inner_->seek(frame);
        position_ = frame;
        ended_ = false;
        md5_.reset();
        if (!frame && info_.md5) md5_ = std::make_unique<FlacMd5>(info_.bitsPerSample);
    }
    std::vector<uint64_t> damage() const override { return inner_->damage(); }

private:
    std::unique_ptr<IDecoder> inner_;
    SourceInfo info_;
    uint64_t position_ = 0;
    bool ended_ = false;
    std::unique_ptr<FlacMd5> md5_;
};

// A part of a file as a track of its own: frame 0 is the part's first, and it ends at the part's end. The neighbor it
// plays on into is told nothing, as the decoder reads the same file past the cut itself.
class PartOfFile final : public IDecoder {
public:
    PartOfFile(std::unique_ptr<IDecoder> inner, const TrackPart& part)
        : inner_(std::move(inner)), info_(inner_->info()), first_(part.first) {
        info_.md5.reset(); // the checksum is the whole file's
        const uint64_t whole = info_.totalFrames;
        if (whole && first_ >= whole) throw Error(ErrorCode::DecodeFailed, "the track starts past the file's end");
        info_.totalFrames = part.end ? (whole ? std::min(*part.end, whole) : *part.end) - first_ : whole ? whole - first_ : 0;
        if (first_) inner_->seek(first_);
    }
    const SourceInfo& info() const override {
        if (!info_.totalFrames)
            if (const auto whole = inner_->info().totalFrames; whole > first_) info_.totalFrames = whole - first_;
        return info_;
    }
    uint64_t estimatedFrames() const override {
        const auto whole = inner_->estimatedFrames();
        return whole > first_ ? whole - first_ : 0;
    }
    size_t read(int32_t* dst, size_t frames) override { return counted(inner_->read(dst, left(frames))); }
    bool readsFloat() const override { return inner_->readsFloat(); }
    size_t readFloat(float* dst, size_t frames) override { return counted(inner_->readFloat(dst, left(frames))); }
    void seek(uint64_t frame) override {
        if (const auto total = info().totalFrames; total && frame >= total)
            throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        inner_->seek(first_ + frame);
        position_ = frame;
    }
    std::vector<uint64_t> damage() const override {
        const auto end = info().totalFrames ? first_ + info().totalFrames : UINT64_MAX;
        std::vector<uint64_t> damage;
        for (const uint64_t at : inner_->damage())
            if (at >= first_ && at < end) damage.push_back(at - first_);
        return damage;
    }

private:
    size_t left(size_t frames) const {
        const auto total = info().totalFrames;
        return total ? size_t(std::min<uint64_t>(frames, total - std::min(total, position_))) : frames;
    }
    size_t counted(size_t got) {
        position_ += got;
        return got;
    }

    std::unique_ptr<IDecoder> inner_;
    mutable SourceInfo info_;
    uint64_t first_;
    uint64_t position_ = 0;
};

#ifndef __APPLE__
// Removes the encoder delay and padding an MP4 declares, which Media Foundation leaves in. The inner decoder must
// seek exactly.
class TrimDelay final : public IDecoder {
public:
    TrimDelay(std::unique_ptr<IDecoder> inner, const EncoderTrim& trim)
        : inner_(std::move(inner)), info_(inner_->info()), priming_(trim.priming) {
        info_.totalFrames = trim.validFrames(info_.totalFrames);
        lengthKnown_ = info_.totalFrames != 0;
        if (priming_) inner_->seek(priming_);
    }
    const SourceInfo& info() const override { return info_; }
    size_t read(int32_t* dst, size_t frames) override { return counted(inner_->read(dst, wanted(frames)), frames); }
    bool readsFloat() const override { return inner_->readsFloat(); }
    size_t readFloat(float* dst, size_t frames) override { return counted(inner_->readFloat(dst, wanted(frames)), frames); }
    void seek(uint64_t frame) override {
        if (lengthKnown_ && frame >= info_.totalFrames) throw Error(ErrorCode::SeekFailed, "seek target is past the end");
        inner_->seek(priming_ + frame);
        position_ = frame;
    }
    std::vector<uint64_t> damage() const override {
        auto damage = inner_->damage();
        for (auto& at : damage) at = at > priming_ ? at - priming_ : 0;
        damage.erase(std::unique(damage.begin(), damage.end()), damage.end());
        return damage;
    }

private:
    size_t wanted(size_t frames) const {
        return lengthKnown_ ? size_t(std::min<uint64_t>(frames, info_.totalFrames - position_)) : frames;
    }
    // A length neither the file nor the stream declares is the frames read once a read reaches the end.
    size_t counted(size_t got, size_t asked) {
        position_ += got;
        if (!got && asked && !lengthKnown_) info_.totalFrames = position_;
        return got;
    }

    std::unique_ptr<IDecoder> inner_;
    SourceInfo info_;
    uint64_t priming_;
    uint64_t position_ = 0;
    bool lengthKnown_ = false;
};

std::optional<EncoderTrim> aacTrim(const std::filesystem::path& path, const SourceInfo& info) {
    // A trim that starts past the end of the stream, as a damaged edit list may say, is not kept: the file plays whole.
    const auto trim = mp4EncoderTrim(path, info.sampleRate);
    return trim && (!info.totalFrames || trim->priming < info.totalFrames) ? trim : std::nullopt;
}
#endif

} // namespace

size_t IDecoder::readFloat(float*, size_t) {
    throw Error(ErrorCode::UnsupportedStream, "this decoder has no float output");
}

SourceInfo probeAacInfo(const std::filesystem::path& path) {
    auto info = openSystemAac(path, 24)->info();
#ifndef __APPLE__
    if (const auto trim = aacTrim(path, info)) info.totalFrames = trim->validFrames(info.totalFrames);
#endif
    return info;
}

namespace {

// The built-in decoder with the corrections it needs for `format` (docs/Plan.md §3.1).
std::unique_ptr<IDecoder> openBuiltin(const std::filesystem::path& path, AudioFormat format, uint32_t lossyBits) {
    if (format == AudioFormat::Aac) {
        auto d = openSystemAac(path, lossyBits);
#ifndef __APPLE__
        if (const auto trim = aacTrim(path, d->info())) return std::make_unique<TrimDelay>(std::move(d), *trim);
#endif
        return d;
    }
    // The decoder reads the bitstream as PCM, which the DTS stage decodes and seeks exactly. One sample per word frame
    // makes the data chunk's length exact.
    if (format == AudioFormat::Dts) {
        const auto words = [lossyBits](const std::filesystem::path& file) {
            return openCamelCodec(file, AudioFormat::Dts, lossyBits);
        };
        return openDtsStage(words(path), lossyBits, words);
    }
    return openCamelCodec(path, format, lossyBits);
}

void registerBuiltinOpeners() {
    static std::once_flag once;
    std::call_once(once, [] {
        decoderRegistry().setOpener(decoderId(DecoderKind::Camel),
                                    [](const std::filesystem::path& path, std::string_view id, uint32_t lossyBits) {
                                        AudioFormat format{};
                                        formatFromId(id, format);
                                        return openBuiltin(path, format, lossyBits);
                                    });
    });
}

std::unique_ptr<IDecoder> openProbed(std::string_view decoder, const std::filesystem::path& path, AudioFormat format) {
    if (const auto part = trackPart(path)) return std::make_unique<PartOfFile>(openProbed(decoder, part->file, format), *part);
    // A lossy stream has no source depth; it decodes to 24-bit PCM (docs/Plan.md §3.1).
    constexpr uint32_t kLossyBits = 24;
    registerBuiltinOpeners();
    const std::string_view id = formatId(format);
    const auto entry = decoderRegistry().find(decoder);
    if (!entry || !entry->open || std::find(entry->formats.begin(), entry->formats.end(), id) == entry->formats.end())
        throw Error(ErrorCode::UnsupportedStream,
                    (entry ? entry->name : std::string(decoder)) + " cannot decode " + formatName(format));
    auto d = entry->open(path, id, format == AudioFormat::Dsd ? 0 : kLossyBits);
    if (format == AudioFormat::Dsd) return d;
    // The player supports 16/24-bit integer PCM sources only (docs/Plan.md §3.1).
    if (const auto bits = d->info().bitsPerSample; bits != 16 && bits != 24)
        throw Error(ErrorCode::UnsupportedStream, std::to_string(bits) + "-bit sources are not supported (16/24-bit only)");
    SourceInfo parsed;
    if (format == AudioFormat::Flac && readFlacStreamInfo(path, parsed))
        return std::make_unique<WithStreamInfo>(std::move(d), parsed);
    return d;
}

} // namespace

std::unique_ptr<IDecoder> openDecoder(std::string_view decoder, const std::filesystem::path& path) {
    return openProbed(decoder, path, probeFormat(path));
}

std::unique_ptr<IDecoder> openDecoder(DecoderKind kind, const std::filesystem::path& path) {
    return openDecoder(decoderId(kind), path);
}

std::unique_ptr<IDecoder> openDecoder(DecoderKind kind, const std::filesystem::path& path, AudioFormat format) {
    return openProbed(decoderId(kind), path, format);
}

} // namespace camel::audio
