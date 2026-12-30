// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/DecimalNumber.h"

#include <xlocale.h>

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>

namespace camel::platform {

std::from_chars_result decimalFromChars(const char* first, const char* last, double& value) {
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
}

} // namespace camel::platform
