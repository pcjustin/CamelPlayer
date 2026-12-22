// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <codecs_abi.h>

#include <filesystem>
#include <string>

#include "Common/AudioTypes.h"
#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"

namespace camel::audio {

inline void checkCodec(int32_t code, const char* why) {
    if (code == CODEC_OK) return;
    const auto kind = code == CODEC_E_IO            ? ErrorCode::FileOpen
                      : code == CODEC_E_UNSUPPORTED ? ErrorCode::UnsupportedStream
                      : code == CODEC_E_PAST_END    ? ErrorCode::SeekFailed
                                                    : ErrorCode::DecodeFailed;
    throw Error(kind, std::string("camel_codecs: ") + why);
}

inline int64_t readCodecSource(void* context, uint64_t offset, uint8_t* out, size_t len) {
    const auto got = static_cast<const platform::FileHandle*>(context)->readAt(offset, out, len);
    return got ? int64_t(*got) : CODEC_E_IO;
}

inline CodecSource codecSource(platform::FileHandle& file, const std::filesystem::path& path) {
    const auto size = file.size();
    if (!size) throw Error(ErrorCode::FileOpen, "cannot open " + utf8Of(path));
    return {&file, *size, &readCodecSource};
}

} // namespace camel::audio
