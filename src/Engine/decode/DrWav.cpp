// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// WAV and AIFF through dr_wav (dr_libs, header-only).
#include "Engine/decode/DecoderImpl.h"

#include <cstdio>
#include <memory>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include <dr_wav.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "Common/platform/Files.h"

namespace camel::audio {
namespace {

size_t readFile(void* file, void* bytes, size_t size) {
    return std::fread(bytes, 1, size, static_cast<std::FILE*>(file));
}

drwav_bool32 seekFile(void* file, int offset, drwav_seek_origin origin) {
    const int whence = origin == DRWAV_SEEK_CUR ? SEEK_CUR : origin == DRWAV_SEEK_END ? SEEK_END : SEEK_SET;
    return platform::seekIn(static_cast<std::FILE*>(file), offset, whence);
}

drwav_bool32 tellFile(void* file, drwav_int64* position) {
    *position = platform::positionIn(static_cast<std::FILE*>(file));
    return DRWAV_TRUE;
}

class DrWav final : public IDecoder {
public:
    explicit DrWav(const std::filesystem::path& path) : file_(platform::openToRead(path), &std::fclose) {
        if (!file_ || !drwav_init(&wav_, readFile, seekFile, tellFile, file_.get(), nullptr))
            throw Error(ErrorCode::FileOpen, "drwav_init failed");
        if (wav_.translatedFormatTag != DR_WAVE_FORMAT_PCM) {
            drwav_uninit(&wav_);
            throw Error(ErrorCode::UnsupportedStream, "dr_wav: only integer PCM is supported");
        }
        info_.sampleRate = wav_.sampleRate;
        info_.channels = wav_.channels;
        info_.bitsPerSample = wav_.bitsPerSample;
        info_.totalFrames = wav_.totalPCMFrameCount;
    }

    ~DrWav() override { drwav_uninit(&wav_); }
    DrWav(const DrWav&) = delete;
    DrWav& operator=(const DrWav&) = delete;

    const SourceInfo& info() const override { return info_; }

    size_t read(int32_t* dst, size_t frames) override {
        if (!frames) return 0;
        const drwav_uint64 got = drwav_read_pcm_frames_s32(&wav_, frames, dst);
        // dr_wav stops early instead of reporting truncated data; treat a short read before the end as an error.
        if (got == 0 && wav_.readCursorInPCMFrames < info_.totalFrames)
            throw Error(ErrorCode::DecodeFailed, "dr_wav: data ends at frame " + std::to_string(wav_.readCursorInPCMFrames));
        const int shift = 32 - int(info_.bitsPerSample);
        for (size_t i = 0, n = size_t(got) * info_.channels; i < n; i++) dst[i] >>= shift;
        return size_t(got);
    }

    void seek(uint64_t frame) override {
        if (!drwav_seek_to_pcm_frame(&wav_, frame)) throw Error(ErrorCode::SeekFailed, "drwav_seek_to_pcm_frame failed");
    }

private:
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_;
    drwav wav_{};
    SourceInfo info_;
};

} // namespace

std::unique_ptr<IDecoder> openDrWav(const std::filesystem::path& path) {
    return std::make_unique<DrWav>(path);
}

} // namespace camel::audio
