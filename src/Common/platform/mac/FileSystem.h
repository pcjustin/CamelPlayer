// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <sys/mount.h>
#include <sys/stat.h>

#include <filesystem>
#include <optional>
#include <string>

#include "Common/platform/FileIdentity.h"

namespace camel::platform {

// The mount holding `path`, or holding its nearest existing parent when `path` is not there.
std::optional<struct statfs> mountOf(const std::filesystem::path& path);
bool isLocal(const struct statfs& mount);
std::string volumeUuid(const struct statfs& mount);
std::string volumeName(const struct statfs& mount);

// Without the volume key, as a folder listing gives it.
FileVersion versionOfStat(const struct stat& info);

} // namespace camel::platform
