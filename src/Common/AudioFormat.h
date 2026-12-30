// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Logical audio formats and the capability registry (docs/Plan.md §3.1).
#pragma once
#include <cstdint>
#include <string_view>

namespace camel::audio {

// Keyed by codec, not extension: M4A AAC and M4A ALAC are different formats. Dts is a DTS bitstream posing as PCM in a
// WAVE file (DTS-CD), which a PCM decoder would play as noise; Adpcm is IMA or Microsoft ADPCM in a WAVE file.
enum class AudioFormat : uint8_t { Flac, Alac, Wav, Aiff, Aac, Mp3, Dsd, Dts, Adpcm, Ape };
inline constexpr const char* kDecoderName = "CamelPlayer";
constexpr AudioFormat kAllFormats[] = {AudioFormat::Flac,  AudioFormat::Alac, AudioFormat::Wav, AudioFormat::Aiff,
                                       AudioFormat::Aac,   AudioFormat::Mp3,  AudioFormat::Dsd, AudioFormat::Dts,
                                       AudioFormat::Adpcm, AudioFormat::Ape};

const char* formatId(AudioFormat format);
const char* formatName(AudioFormat format);
bool formatFromId(std::string_view id, AudioFormat& out);

// Lossy bitstreams have no source PCM depth; their decoded output is offered as 16- or 24-bit PCM (docs/Plan.md §3.1).
// ADPCM decodes to exact 16-bit samples, which pass on unchanged.
bool isLossy(AudioFormat format);

} // namespace camel::audio
