// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <cstdint>
#include <string_view>

namespace camel::audio {

// Values are stored, so a removed decoder's is not used again: 0 to 8 were FFmpeg, Symphonia, dr_flac, libsndfile, dr_wav,
// mpg123, dr_mp3, DSD Nexus and minimp3.
enum class DecoderKind : uint8_t { Camel = 9 };
constexpr DecoderKind kAllDecoders[] = {DecoderKind::Camel};

const char* decoderName(DecoderKind kind);
const char* decoderId(DecoderKind kind);
bool decoderFromId(std::string_view id, DecoderKind& out);

} // namespace camel::audio
