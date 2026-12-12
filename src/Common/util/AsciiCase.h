// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <filesystem>
#include <string_view>

namespace camel {

inline std::filesystem::path::value_type asciiLowercased(std::filesystem::path::value_type c) {
    return c >= 'A' && c <= 'Z' ? std::filesystem::path::value_type(c - 'A' + 'a') : c;
}

inline bool sameIgnoringAsciiCase(const std::filesystem::path& a, const std::filesystem::path& b) {
    return std::ranges::equal(a.native(), b.native(), {}, asciiLowercased, asciiLowercased);
}

inline bool startsIgnoringAsciiCase(const std::filesystem::path& path, const std::filesystem::path& start) {
    return sameIgnoringAsciiCase(path.native().substr(0, start.native().size()), start);
}

inline bool sameTextIgnoringAsciiCase(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, {}, asciiLowercased, asciiLowercased);
}

} // namespace camel
