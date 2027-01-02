// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/FormatProbe.h"

#include <cstdint>
#include <optional>

#include "Common/AudioTypes.h"
#include "Common/TrackPart.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/CodecSource.h"
#include "Engine/decode/DecoderImpl.h"

namespace camel::audio {
namespace {

uint64_t mp3Length(const std::filesystem::path& path, uint32_t which) {
    platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::Reading);
    const CodecSource source = codecSource(file, path);
    uint64_t count = 0;
    return codec_mp3_length(&source, which, &count) == CODEC_OK ? count : 0;
}

} // namespace

AudioFormat probeFormat(const std::filesystem::path& path) {
    if (const auto part = trackPart(path)) return probeFormat(part->file);
    if (const auto format = formatByContent(path)) return *format;
    throw Error(ErrorCode::UnsupportedStream, "unrecognized audio format");
}

uint64_t vbriSamples(const std::filesystem::path& path) {
    return mp3Length(path, CODEC_MP3_VBRI_SAMPLES);
}

uint32_t xingFrames(const std::filesystem::path& path) {
    return uint32_t(mp3Length(path, CODEC_MP3_XING_FRAMES));
}

uint64_t headerlessSamples(const std::filesystem::path& path) {
    return mp3Length(path, CODEC_MP3_HEADERLESS_SAMPLES);
}

std::optional<EncoderTrim> mp4EncoderTrim(const std::filesystem::path& path, uint32_t sampleRate) {
    platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::Reading);
    const CodecSource source = codecSource(file, path);
    CodecTrim found{};
    if (codec_mp4_trim(&source, sampleRate, &found) != CODEC_OK || !found.found) return std::nullopt;
    return EncoderTrim{found.priming, found.frames, found.has_padding ? std::optional(found.padding) : std::nullopt};
}

} // namespace camel::audio
