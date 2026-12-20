// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace camel::platform {

bool isUtf8(std::string_view text);
std::string utf8FromSystemEncoding(std::string_view text);
std::string utf8FromDosEncoding(std::string_view text);
// Nothing when some of `text` is no character of that Windows code page.
std::optional<std::string> utf8FromCodePage(std::string_view text, uint32_t codePage);
std::string utf8FromUtf16(std::u16string_view text);
std::u16string utf16FromUtf8(std::string_view text);

} // namespace camel::platform
