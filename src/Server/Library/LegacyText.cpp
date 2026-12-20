// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/LegacyText.h"

#include <unicode/ucsdet.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

#include "Common/platform/TextEncoding.h"

namespace camel::server {

namespace {

constexpr uint32_t kBig5 = 950, kLatin = 1252;
// ICU's name of what it detects, and the Windows code page that holds it and more.
constexpr std::pair<std::string_view, uint32_t> kEncodings[] = {
    {"Big5", kBig5}, {"GB18030", 936}, {"Shift_JIS", 932}, {"EUC-KR", 949}, {"ISO-8859-1", kLatin}, {"windows-1252", kLatin}};
// What ICU gives a double-byte encoding it saw ten characters of or fewer.
constexpr int32_t kTooShort = 10;

// 0 when there is too little to tell by.
uint32_t codePageOf(std::string_view bytes) {
    UErrorCode error = U_ZERO_ERROR;
    const std::unique_ptr<UCharsetDetector, decltype(&ucsdet_close)> detector(ucsdet_open(&error), ucsdet_close);
    ucsdet_setText(detector.get(), bytes.data(), int32_t(bytes.size()), &error);
    int32_t count = 0;
    const auto* matches = ucsdet_detectAll(detector.get(), &count, &error); // the best first
    for (int32_t i = 0; U_SUCCESS(error) && i < count && ucsdet_getConfidence(matches[i], &error) > kTooShort; ++i) {
        const std::string_view name = ucsdet_getName(matches[i], &error);
        for (const auto& [known, codePage] : kEncodings)
            if (name == known) return codePage;
    }
    return 0;
}

} // namespace

std::string utf8FromLegacy(std::string_view bytes) {
    auto codePage = codePageOf(bytes);
    if (!codePage) codePage = platform::utf8FromCodePage(bytes, kBig5) ? kBig5 : kLatin;
    // By line, so a damaged one costs only itself.
    std::string text;
    for (size_t at = 0; at < bytes.size();) {
        const size_t end = std::min(bytes.find('\n', at), bytes.size() - 1) + 1;
        text += platform::utf8FromCodePage(bytes.substr(at, end - at), codePage).value_or("\n");
        at = end;
    }
    return text;
}

std::string utf8FromText(std::string bytes) {
    if (bytes.starts_with("\xEF\xBB\xBF")) return bytes.substr(3);
    const bool little = bytes.starts_with("\xFF\xFE"), big = bytes.starts_with("\xFE\xFF");
    if (little || big) {
        std::u16string units((bytes.size() - 2) / 2, u'\0');
        std::memcpy(units.data(), bytes.data() + 2, units.size() * 2);
        if (big)
            for (auto& c : units) c = char16_t(((c & 0xFF) << 8) | (c >> 8));
        return platform::utf8FromUtf16(units);
    }
    return platform::isUtf8(bytes) ? bytes : utf8FromLegacy(bytes);
}

} // namespace camel::server
