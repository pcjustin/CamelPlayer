// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <charconv>
#include <string_view>
#include <system_error>

#if defined(__APPLE__)
#include <cctype>
#include <cstdlib>
#include <string>
#include <xlocale.h>
#endif

namespace camel {

// std::from_chars for a double, which the Mac's C++ library has only from macOS 26.
inline std::from_chars_result decimalFromChars(const char* first, const char* last, double& value) {
#if defined(__APPLE__)
    const std::string_view text(first, size_t(last - first));
    const std::string_view unsignedText = text.substr(text.starts_with('-') ? 1 : 0);
    const bool hex = unsignedText.size() > 1 && unsignedText[0] == '0' && (unsignedText[1] | 0x20) == 'x';
    if (text.empty() || std::isspace(static_cast<unsigned char>(text[0])) || text[0] == '+' || hex)
        return {first, std::errc::invalid_argument};
    static locale_t c = newlocale(LC_ALL_MASK, "C", nullptr);
    const std::string copy(text);
    char* end = nullptr;
    const double parsed = strtod_l(copy.c_str(), &end, c);
    if (end == copy.c_str()) return {first, std::errc::invalid_argument};
    value = parsed;
    return {first + (end - copy.c_str()), std::errc{}};
#else
    return std::from_chars(first, last, value);
#endif
}

} // namespace camel
