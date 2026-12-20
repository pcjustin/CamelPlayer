// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

#include "Common/platform/FileHandle.h"
#include "Common/platform/Threads.h"

namespace camel {

// The whole of `file`, or nothing when it cannot be read. Another may hold a file just put in place for a moment, as
// the one renaming it there or a virus scanner looking at it: the read waits up to two seconds for it rather than
// finding nothing.
inline std::optional<std::string> readWholeFile(const std::filesystem::path& file) {
    std::optional<platform::FileHandle> opened;
    for (int attempt = 0; attempt < 100; ++attempt) {
        opened.emplace(file, platform::OpenFor::Reading);
        if (*opened) break;
        if (!platform::meansHeldByAnother(opened->error())) return std::nullopt;
        platform::sleepForOneTimerWait(std::chrono::milliseconds(20));
    }
    auto& source = opened.value();
    if (!source) return std::nullopt;
    std::string bytes;
    char buffer[65536];
    auto got = source.read(buffer, sizeof(buffer));
    for (; got && *got > 0; got = source.read(buffer, sizeof(buffer))) bytes.append(buffer, *got);
    if (!got) return std::nullopt;
    return bytes;
}

} // namespace camel
