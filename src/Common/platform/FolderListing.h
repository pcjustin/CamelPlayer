// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

#include "Common/platform/FileHandle.h"
#include "Common/platform/FileIdentity.h"

namespace camel::platform {

struct FolderEntry {
    std::filesystem::path name;
    bool folder = false;
    bool link = false;
    bool onlineOnly = false;
    std::optional<FileVersion> version;
};

std::optional<std::vector<FolderEntry>> entriesWithVersions(const FileHandle& folder, const std::function<bool()>& cancelled);

enum class ListingEnd : uint8_t { Whole, Stopped, Refused, Interrupted };
struct ListingResult {
    ListingEnd end = ListingEnd::Whole;
    SystemError error = 0;
};
ListingResult listFolder(const std::filesystem::path& folder, const std::function<bool(FolderEntry&)>& takeAndGoOn);

bool isInRecycleBin(const std::filesystem::path& folder);

} // namespace camel::platform
