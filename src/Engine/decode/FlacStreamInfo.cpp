// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/decode/FlacStreamInfo.h"

#include <algorithm>

#include "Common/platform/FileHandle.h"
#include "Common/platform/Paths.h"
#include "Engine/decode/Id3Tags.h"

namespace camel::audio {

bool readFlacStreamInfo(const std::filesystem::path& path, SourceInfo& out) {
    const platform::FileHandle file(platform::pathOfAnyLength(path), platform::OpenFor::SequentialReading);
    if (!file) return false;
    const auto readAt = [&](uint64_t offset, void* buffer, size_t size) { return file.readAt(offset, buffer, size) == size; };
    uint8_t hdr[10];
    bool ok = false;
    if (readAt(0, hdr, 10)) {
        const uint64_t pos = afterId3Tags([&](uint64_t at, uint8_t* header) { return readAt(at, header, 10); });
        uint8_t b[4 + 4 + 34]; // "fLaC", block header, STREAMINFO body
        if (readAt(pos, b, sizeof b) && b[0] == 'f' && b[1] == 'L' && b[2] == 'a' && b[3] == 'C' && (b[4] & 0x7f) == 0 &&
            b[5] == 0 && b[6] == 0 && b[7] == 34) {
            const uint8_t* s = b + 8;
            SourceInfo parsed;
            parsed.sampleRate = (uint32_t(s[10]) << 12) | (uint32_t(s[11]) << 4) | (s[12] >> 4);
            parsed.channels = ((s[12] >> 1) & 7) + 1;
            parsed.bitsPerSample = (((s[12] & 1) << 4) | (s[13] >> 4)) + 1;
            parsed.totalFrames = (uint64_t(s[13] & 0x0f) << 32) | (uint64_t(s[14]) << 24) | (uint64_t(s[15]) << 16) |
                                 (uint64_t(s[16]) << 8) | s[17];
            std::array<uint8_t, 16> md5;
            std::copy(s + 18, s + 34, md5.begin());
            if (std::any_of(md5.begin(), md5.end(), [](uint8_t x) { return x != 0; })) parsed.md5 = md5;
            if (parsed.sampleRate && parsed.bitsPerSample >= 4) {
                out = parsed;
                ok = true;
            }
        }
    }
    return ok;
}

} // namespace camel::audio
