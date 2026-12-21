// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace camel {

std::filesystem::path pathFromUtf8(std::string_view text);
std::string utf8Of(const std::filesystem::path& path);

namespace platform {

std::filesystem::path pathOfAnyLength(const std::filesystem::path& path);
std::filesystem::path extendedSpelling(const std::filesystem::path& path);
std::filesystem::path usualSpelling(const std::filesystem::path& path);
// Each name in the case its folder lists it, which an SMB share does not give the path it was opened by.
std::filesystem::path spellingOnDisk(const std::filesystem::path& path);

} // namespace platform

} // namespace camel
