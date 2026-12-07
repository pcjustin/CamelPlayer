// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <string>
#include <string_view>

namespace camel::platform {

bool isUtf8(std::string_view text);
std::string utf8FromSystemEncoding(std::string_view text);
std::string utf8FromDosEncoding(std::string_view text);
std::string utf8FromUtf16(std::u16string_view text);
std::u16string utf16FromUtf8(std::string_view text);

} // namespace camel::platform
