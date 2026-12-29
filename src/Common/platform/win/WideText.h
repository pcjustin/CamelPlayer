// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace camel {

std::string toUtf8(std::wstring_view w);
std::wstring toWide(std::string_view s);
std::wstring longPath(const std::filesystem::path& p);
std::wstring withDriveSeparator(const std::filesystem::path& path);

} // namespace camel
