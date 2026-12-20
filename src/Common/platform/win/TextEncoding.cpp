// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/TextEncoding.h"

#include <windows.h>

#include "Common/platform/win/WideText.h"

namespace camel::platform {

namespace {

constexpr UINT kDosCodePage = 437;

std::optional<std::string> decoded(std::string_view text, UINT codePage, DWORD flags) {
    if (text.empty()) return std::string{};
    const int length = MultiByteToWideChar(codePage, flags, text.data(), int(text.size()), nullptr, 0);
    if (length <= 0) return std::nullopt;
    std::wstring wide(size_t(length), L'\0');
    MultiByteToWideChar(codePage, flags, text.data(), int(text.size()), wide.data(), length);
    return toUtf8(wide);
}

} // namespace

bool isUtf8(std::string_view text) {
    return text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0) > 0;
}

std::string utf8FromSystemEncoding(std::string_view text) {
    return decoded(text, CP_ACP, 0).value_or(std::string{});
}

std::string utf8FromDosEncoding(std::string_view text) {
    return decoded(text, kDosCodePage, 0).value_or(std::string{});
}

std::optional<std::string> utf8FromCodePage(std::string_view text, uint32_t codePage) {
    return decoded(text, codePage, MB_ERR_INVALID_CHARS);
}

std::string utf8FromUtf16(std::u16string_view text) {
    return toUtf8(std::wstring(text.begin(), text.end()));
}

std::u16string utf16FromUtf8(std::string_view text) {
    const std::wstring wide = toWide(text);
    return {wide.begin(), wide.end()};
}

} // namespace camel::platform
