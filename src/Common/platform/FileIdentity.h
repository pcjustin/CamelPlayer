// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "Common/platform/FileHandle.h"

namespace camel::platform {

struct FileVersion {
    int64_t size = 0, mtime = 0, volume = 0;
    std::vector<uint8_t> index;
    int64_t created = 0;
    std::string volumeKey;
    std::vector<uint8_t> legacyIndex;

    // `volume` is not compared: the Mac numbers a volume anew at each mount. `volumeKey` tells local volumes apart.
    bool operator==(const FileVersion& other) const {
        return size == other.size && mtime == other.mtime && index == other.index && created == other.created &&
               volumeKey == other.volumeKey;
    }
    bool sameFile(const FileVersion& other) const {
        if (other.created == 0 && other.index.size() == 8) return volume == other.volume && legacyIndex == other.index;
        return index == other.index && created == other.created && volumeKey == other.volumeKey;
    }
};

FileVersion versionOf(const FileHandle& file, const std::filesystem::path& path);
bool isFolderItself(const FileHandle& file);

} // namespace camel::platform
