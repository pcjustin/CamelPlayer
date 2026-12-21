// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace camel::platform {

std::u16string lowercased(std::u16string text);
std::string lowercased(const std::string& text);
std::filesystem::path lowercasedPath(const std::filesystem::path& path);
// The library's key for a path: lowercased on Windows, whose file systems ignore case; as spelled on the Mac, where a
// share may not find a name in another case.
std::filesystem::path pathKey(const std::filesystem::path& path);
std::u16string katakanaAsHiragana(std::u16string_view text);
std::optional<std::u16string> normalizedKc(std::u16string_view text);
bool sameIgnoringCase(const std::filesystem::path& a, const std::filesystem::path& b);

} // namespace camel::platform
