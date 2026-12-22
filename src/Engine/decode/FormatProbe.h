// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Identifies a file's container and codec from its contents; the extension is ignored (docs/Plan.md §3.1).
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>

#include "Common/AudioFormat.h"
#include "Common/AudioTypes.h"

namespace camel::audio {

// Throws Error (FileOpen when unreadable, UnsupportedStream when unrecognized or an unsupported codec/profile).
AudioFormat probeFormat(const std::filesystem::path& path);

// Reads an MP3's stream parameters. A length the file does not declare, or declares wrongly, is an estimate and sets
// `estimated`; playing the file to its end supplies the exact one.
SourceInfo probeMp3Info(const std::filesystem::path& path, bool& estimated);

// Reads AAC container timing without decoding or seeking through encoder priming.
SourceInfo probeAacInfo(const std::filesystem::path& path);

// The samples of the frames an MP3's VBRI header counts after its own, 0 without one: an estimate, frames times samples
// a frame.
uint64_t vbriSamples(const std::filesystem::path& path);

// The samples of an MP3 with no header, estimated from its sound alone, without the tags at its end: by the frame size
// where its first frames share one bitrate, else from the frames of windows read across it, as a first frame's bitrate
// can be a minute off on a stream whose bitrate varies. 0 for anything that is not MPEG audio.
uint64_t headerlessSamples(const std::filesystem::path& path);

// The frames an MP3's Xing (VBR) header counts after its own, 0 without one.
uint32_t xingFrames(const std::filesystem::path& path);

// Encoder delay and valid length an MP4 declares for its audio track, in frames at `sampleRate`: the edit list, or else
// iTunes' iTunSMPB tag. nullopt when the file declares neither (or more than one edit), so nothing can be trimmed.
struct EncoderTrim {
    uint64_t priming = 0;
    uint64_t frames = 0; // 0 when an edit of length 0 leaves it to the stream, as a fragmented or empty_moov file's does
    // The valid frames of a stream that counts `streamFrames` with the priming; 0 while neither knows.
    uint64_t validFrames(uint64_t streamFrames) const {
        return frames ? frames : streamFrames > priming ? streamFrames - priming : 0;
    }
};
std::optional<EncoderTrim> mp4EncoderTrim(const std::filesystem::path& path, uint32_t sampleRate);

} // namespace camel::audio
