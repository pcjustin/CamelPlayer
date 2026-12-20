// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/TextEncoding.h"

#include <CoreFoundation/CoreFoundation.h>
#include <unicode/ustring.h>

#include <array>
#include <utility>

namespace camel::platform {

namespace {

// macOS has no ANSI code page; the user's first language picks the one Windows would use for it.
CFStringEncoding windowsEncodingOfTheUsersLanguage() {
    static const CFStringEncoding encoding = [] {
        std::string language;
        if (CFArrayRef languages = CFLocaleCopyPreferredLanguages()) {
            char name[64] = {};
            if (CFArrayGetCount(languages) > 0 &&
                CFStringGetCString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages, 0)), name, sizeof name,
                                   kCFStringEncodingUTF8))
                language = name;
            CFRelease(languages);
        }
        constexpr std::array<std::pair<const char*, UInt32>, 33> kCodePages{{
            {"zh-Hant", 950}, {"zh-TW", 950}, {"zh-HK", 950}, {"zh-MO", 950}, {"zh", 936},  {"ja", 932},  {"ko", 949},
            {"th", 874},      {"vi", 1258},   {"ru", 1251},   {"uk", 1251},   {"be", 1251}, {"bg", 1251}, {"sr", 1251},
            {"mk", 1251},     {"kk", 1251},   {"el", 1253},   {"tr", 1254},   {"he", 1255}, {"ar", 1256}, {"fa", 1256},
            {"lt", 1257},     {"lv", 1257},   {"et", 1257},   {"pl", 1250},   {"cs", 1250}, {"sk", 1250}, {"hu", 1250},
            {"ro", 1250},     {"hr", 1250},   {"sl", 1250},   {"bs", 1250},   {"sq", 1250},
        }};
        UInt32 codePage = 1252;
        for (const auto& [prefix, page] : kCodePages) {
            const std::string_view start(prefix);
            if (language.starts_with(start) && (language.size() == start.size() || language[start.size()] == '-')) {
                codePage = page;
                break;
            }
        }
        return CFStringConvertWindowsCodepageToEncoding(codePage);
    }();
    return encoding;
}

std::optional<std::string> decoded(std::string_view text, CFStringEncoding encoding) {
    if (text.empty()) return std::string{};
    CFStringRef string =
        CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), CFIndex(text.size()), encoding, false);
    if (!string) return std::nullopt;
    std::u16string wide(size_t(CFStringGetLength(string)), u'\0');
    CFStringGetCharacters(string, CFRangeMake(0, CFIndex(wide.size())), reinterpret_cast<UniChar*>(wide.data()));
    CFRelease(string);
    return utf8FromUtf16(wide);
}

} // namespace

bool isUtf8(std::string_view text) {
    UErrorCode status = U_ZERO_ERROR;
    int32_t length = 0;
    u_strFromUTF8(nullptr, 0, &length, text.data(), int32_t(text.size()), &status);
    return status != U_INVALID_CHAR_FOUND && status != U_ILLEGAL_ARGUMENT_ERROR;
}

std::string utf8FromSystemEncoding(std::string_view text) {
    return decoded(text, windowsEncodingOfTheUsersLanguage()).value_or(std::string{});
}

std::string utf8FromDosEncoding(std::string_view text) {
    return decoded(text, kCFStringEncodingDOSLatinUS).value_or(std::string{});
}

std::optional<std::string> utf8FromCodePage(std::string_view text, uint32_t codePage) {
    return decoded(text, CFStringConvertWindowsCodepageToEncoding(codePage));
}

std::string utf8FromUtf16(std::u16string_view text) {
    if (text.empty()) return {};
    std::string out(text.size() * 3, '\0');
    UErrorCode status = U_ZERO_ERROR;
    int32_t length = 0;
    u_strToUTF8WithSub(out.data(), int32_t(out.size()), &length, text.data(), int32_t(text.size()), 0xFFFD, nullptr, &status);
    out.resize(U_SUCCESS(status) ? size_t(length) : 0);
    return out;
}

std::u16string utf16FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    std::u16string out(text.size(), u'\0');
    UErrorCode status = U_ZERO_ERROR;
    int32_t length = 0;
    u_strFromUTF8WithSub(out.data(), int32_t(out.size()), &length, text.data(), int32_t(text.size()), 0xFFFD, nullptr, &status);
    out.resize(U_SUCCESS(status) ? size_t(length) : 0);
    return out;
}

} // namespace camel::platform
