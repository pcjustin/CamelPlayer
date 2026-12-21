// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Paths.h"

#include <cwchar>

#include "Common/platform/win/WideText.h"

namespace camel {

std::filesystem::path pathFromUtf8(std::string_view text) {
    return toWide(text);
}

std::string utf8Of(const std::filesystem::path& path) {
    return toUtf8(path.native());
}

namespace platform {

std::filesystem::path pathOfAnyLength(const std::filesystem::path& path) {
    return longPath(path);
}

std::filesystem::path extendedSpelling(const std::filesystem::path& path) {
    const std::wstring& text = path.native();
    if (text.starts_with(LR"(\\?\)")) return path;
    return text.starts_with(LR"(\\)") ? LR"(\\?\UNC\)" + text.substr(2) : LR"(\\?\)" + text;
}

std::filesystem::path usualSpelling(const std::filesystem::path& path) {
    const std::wstring& text = path.native();
    if (_wcsnicmp(text.c_str(), LR"(\\?\UNC\)", 8) == 0) return LR"(\\)" + text.substr(8);
    if (text.starts_with(LR"(\\?\)")) return text.substr(4);
    return path;
}

std::filesystem::path spellingOnDisk(const std::filesystem::path& path) {
    return path;
}

} // namespace platform

} // namespace camel
