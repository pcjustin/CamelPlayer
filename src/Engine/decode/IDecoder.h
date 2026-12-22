// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Decoder interface (docs/Plan.md §16.3). The final player keeps this interface for every format.
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "Common/AudioFormat.h"
#include "Common/AudioTypes.h"
#include "Common/DecoderKind.h"

namespace camel::audio {

class IDecoder {
public:
    virtual ~IDecoder() = default;

    // info().totalFrames is exact, or 0 while unknown. A decoder that learns the length while it plays (mpg123 scans an
    // MP3 in the background) updates it, and estimatedFrames() is the length to show until then (0 for none).
    virtual const SourceInfo& info() const = 0;
    virtual uint64_t estimatedFrames() const { return 0; }

    // Reads up to `frames` frames into `dst` (frames * channels values), interleaved and right-aligned
    // to info().bitsPerSample. Returns the number of frames read; 0 means end of stream.
    // Throws camel::audio::Error (DecodeFailed) on corrupt data.
    virtual size_t read(int32_t* dst, size_t frames) = 0;

    // Positions the stream so the next read() starts exactly at `frame`. Throws Error (SeekFailed).
    virtual void seek(uint64_t frame) = 0;
    // The same for a decoder whose seek() may land near the target rather than wait for where it is exactly.
    virtual void seekExactly(uint64_t frame) { seek(frame); }

    // Where damaged audio was given as silence so far: the first frame of each stretch, rising.
    virtual std::vector<uint64_t> damage() const { return {}; }

    // Lossy decoders also offer their float output (full scale +-1), which the Engine quantizes once with dither;
    // read() returns the same samples rounded to info().bitsPerSample. Mixing the two reads is allowed.
    virtual bool readsFloat() const { return false; }
    virtual size_t readFloat(float* dst, size_t frames);

    // The track plays on without a gap into `next`, or after `previous`. A decoder whose frames can straddle two files,
    // as a DTS-CD ripped track by track cuts one at each track change, reads what it needs of the neighbor; others
    // ignore it. playsOnInto may be called while another thread reads.
    virtual void playsOnInto(const std::filesystem::path& /*next*/) {}
    virtual void followsOn(const std::filesystem::path& /*previous*/) {}
};

inline constexpr std::string_view kFlacCutShort = "FLAC frame count does not match STREAMINFO";
inline constexpr std::string_view kFlacMd5Mismatch = "FLAC MD5 mismatch";

// Opens `path` with the chosen decoder. Lossy formats decode to 24-bit PCM.
// Throws Error (FileOpen / UnsupportedStream / DecodeFailed).
std::unique_ptr<IDecoder> openDecoder(DecoderKind kind, const std::filesystem::path& path);
// The same for a file whose format probeFormat() has just given, which is not probed again.
std::unique_ptr<IDecoder> openDecoder(DecoderKind kind, const std::filesystem::path& path, AudioFormat format);
// The same for any decoder in decoderRegistry() by its ID (docs/Extension-points.md #1).
std::unique_ptr<IDecoder> openDecoder(std::string_view decoder, const std::filesystem::path& path);

// The length, in frames, the library knows for an MP3: exact, as measured when it last played or declared by its
// header, or `estimated` when it was scanned. It is the length mpg123 shows until its scan measures it, and what places
// a seek the scan has not reached yet; only an exact one is taken as exact. Kept for a few recent files.
void rememberLibraryLength(const std::filesystem::path& path, uint64_t frames, bool estimated);

} // namespace camel::audio
