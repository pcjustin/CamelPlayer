// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// FLAC through dr_flac (dr_libs, header-only).
#include "Engine/decode/DecoderImpl.h"

#include <cstdio>
#include <memory>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include <dr_flac.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "Common/platform/Files.h"

namespace camel::audio {
namespace {

size_t readFile(void* file, void* bytes, size_t size) {
    return std::fread(bytes, 1, size, static_cast<std::FILE*>(file));
}

drflac_bool32 seekFile(void* file, int offset, drflac_seek_origin origin) {
    const int whence = origin == DRFLAC_SEEK_CUR ? SEEK_CUR : origin == DRFLAC_SEEK_END ? SEEK_END : SEEK_SET;
    return platform::seekIn(static_cast<std::FILE*>(file), offset, whence);
}

drflac_bool32 tellFile(void* file, drflac_int64* position) {
    *position = platform::positionIn(static_cast<std::FILE*>(file));
    return DRFLAC_TRUE;
}

class DrFlac final : public IDecoder {
public:
    explicit DrFlac(const std::filesystem::path& path) : file_(platform::openToRead(path), &std::fclose) {
        if (file_) flac_ = drflac_open(readFile, seekFile, tellFile, file_.get(), nullptr);
        if (!flac_) throw Error(ErrorCode::FileOpen, "drflac_open failed");
        info_.sampleRate = flac_->sampleRate;
        info_.channels = flac_->channels;
        info_.bitsPerSample = flac_->bitsPerSample;
        info_.totalFrames = flac_->totalPCMFrameCount;
        if (!info_.bitsPerSample || info_.bitsPerSample > 32) {
            drflac_close(flac_);
            throw Error(ErrorCode::UnsupportedStream, "dr_flac: unexpected bit depth");
        }
    }

    ~DrFlac() override { drflac_close(flac_); }

    const SourceInfo& info() const override { return info_; }

    size_t read(int32_t* dst, size_t frames) override {
        if (!frames) return 0;
        drflac_uint64 got = drflac_read_pcm_frames_s32(flac_, frames, dst);
        // dr_flac stops early instead of reporting corrupt frames; treat a short read before the end as an error.
        if (got == 0 && info_.totalFrames && flac_->currentPCMFrame < info_.totalFrames)
            throw Error(ErrorCode::DecodeFailed, "dr_flac: decoding stopped at frame " + std::to_string(flac_->currentPCMFrame));
        const int shift = 32 - int(info_.bitsPerSample);
        if (shift)
            for (size_t i = 0, n = size_t(got) * info_.channels; i < n; i++) dst[i] >>= shift;
        return size_t(got);
    }

    void seek(uint64_t frame) override {
        if (!drflac_seek_to_pcm_frame(flac_, frame)) throw Error(ErrorCode::SeekFailed, "drflac_seek_to_pcm_frame failed");
    }

private:
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_;
    drflac* flac_ = nullptr;
    SourceInfo info_;
};

} // namespace

std::unique_ptr<IDecoder> openDrFlac(const std::filesystem::path& path) {
    return std::make_unique<DrFlac>(path);
}

} // namespace camel::audio
