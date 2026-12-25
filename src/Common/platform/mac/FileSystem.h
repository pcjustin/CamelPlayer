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

std::optional<struct statfs> mountOf(const std::filesystem::path& path);
bool isLocal(const struct statfs& mount);
std::string volumeUuid(const struct statfs& mount);
std::string volumeName(const struct statfs& mount);

FileVersion versionOfStat(const struct stat& info);

} // namespace camel::platform
