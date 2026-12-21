// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/TextFolding.h"

#include <CoreFoundation/CoreFoundation.h>
#include <unicode/uchar.h>
#include <unicode/utf16.h>

#include "Common/platform/TextEncoding.h"

namespace camel::platform {

namespace {

// One code point for one, as Windows' invariant LCMAP_LOWERCASE does, so the length never changes.
template <UChar32 (*Map)(UChar32)> std::u16string mappedOneByOne(std::u16string text) {
    for (int32_t i = 0, size = int32_t(text.size()); i < size;) {
        const int32_t start = i;
        UChar32 c = 0;
        U16_NEXT(text.data(), i, size, c);
        const UChar32 mapped = Map(c);
        if (U16_LENGTH(mapped) != i - start) continue;
        int32_t at = start;
        bool unused = false;
        U16_APPEND(text.data(), at, size, mapped, unused);
    }
    return text;
}

// What Windows' NormalizeString refuses: an unpaired surrogate or a noncharacter.
bool refusedByWindows(std::u16string_view text) {
    for (int32_t i = 0, size = int32_t(text.size()); i < size;) {
        UChar32 c = 0;
        U16_NEXT(text.data(), i, size, c);
        if (U_IS_SURROGATE(c) || U_IS_UNICODE_NONCHAR(c)) return true;
    }
    return false;
}

} // namespace

std::u16string lowercased(std::u16string text) {
    return mappedOneByOne<u_tolower>(std::move(text));
}

std::string lowercased(const std::string& text) {
    return utf8FromUtf16(lowercased(utf16FromUtf8(text)));
}

std::filesystem::path lowercasedPath(const std::filesystem::path& path) {
    return lowercased(path.native());
}

std::filesystem::path pathKey(const std::filesystem::path& path) {
    return path;
}

std::u16string katakanaAsHiragana(std::u16string_view text) {
    std::u16string out(text);
    for (char16_t& c : out)
        if ((c >= u'ァ' && c <= u'ヶ') || c == u'ヽ' || c == u'ヾ') c = char16_t(c - 0x60);
    return out;
}

// CoreFoundation, as the ICU data CamelPlayer links holds only collation.
std::optional<std::u16string> normalizedKc(std::u16string_view text) {
    if (text.empty()) return std::u16string();
    if (refusedByWindows(text)) return std::nullopt;
    CFMutableStringRef normalized = CFStringCreateMutable(nullptr, 0);
    if (!normalized) return std::nullopt;
    CFStringAppendCharacters(normalized, reinterpret_cast<const UniChar*>(text.data()), CFIndex(text.size()));
    CFStringNormalize(normalized, kCFStringNormalizationFormKC);
    // CoreFoundation's KC leaves a half-width voiced mark uncomposed (U+FF76 U+FF9E gives U+30AB U+3099).
    CFStringNormalize(normalized, kCFStringNormalizationFormC);
    std::u16string out(size_t(CFStringGetLength(normalized)), u'\0');
    CFStringGetCharacters(normalized, CFRangeMake(0, CFIndex(out.size())), reinterpret_cast<UniChar*>(out.data()));
    CFRelease(normalized);
    return out;
}

bool sameIgnoringCase(const std::filesystem::path& a, const std::filesystem::path& b) {
    const auto upper = [](const std::filesystem::path& path) { return mappedOneByOne<u_toupper>(utf16FromUtf8(path.native())); };
    return upper(a) == upper(b);
}

} // namespace camel::platform
