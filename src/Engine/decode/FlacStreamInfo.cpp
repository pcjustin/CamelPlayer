// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/FlacStreamInfo.h"

#include <array>

#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/CodecSource.h"

namespace camel::audio {

bool readFlacStreamInfo(const std::filesystem::path& path, SourceInfo& out) {
    platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::SequentialReading);
    const auto size = file.size();
    if (!size) return false;
    const CodecSource source{&file, *size, &readCodecSource};
    CodecInfo info{};
    info.struct_size = sizeof info;
    uint32_t found = 0;
    if (codec_flac_info(&source, &info, &found) != CODEC_OK || !found) return false;
    SourceInfo parsed;
    parsed.sampleRate = info.sample_rate;
    parsed.channels = info.channels;
    parsed.bitsPerSample = info.bits_per_sample;
    parsed.totalFrames = info.total_frames == UINT64_MAX ? 0 : info.total_frames;
    if (info.has_md5) parsed.md5 = std::to_array(info.md5);
    out = parsed;
    return true;
}

} // namespace camel::audio
