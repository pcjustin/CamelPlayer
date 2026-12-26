// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/TextFolding.h"

#include <windows.h>

#include <algorithm>
#include <stdexcept>

#include "Common/platform/win/WideText.h"

#pragma comment(lib, "normaliz.lib")

namespace camel::platform {

namespace {

void lowercase(wchar_t* text, size_t size) {
    if (size && !LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text, int(size), text, int(size), nullptr, nullptr, 0))
        throw std::runtime_error("cannot lowercase text");
}

std::wstring wide(std::u16string_view text) {
    return {text.begin(), text.end()};
}

wchar_t* wide(char16_t* text) {
    return reinterpret_cast<wchar_t*>(text);
}

} // namespace

std::u16string lowercased(std::u16string text) {
    lowercase(wide(text.data()), text.size());
    return text;
}

std::string lowercased(const std::string& text) {
    std::wstring folded = toWide(text);
    lowercase(folded.data(), folded.size());
    return toUtf8(folded);
}

std::filesystem::path lowercasedPath(const std::filesystem::path& path) {
    std::wstring text = path.native();
    lowercase(text.data(), text.size());
    return text;
}

std::filesystem::path pathKey(const std::filesystem::path& path) {
    return lowercasedPath(path);
}

std::u16string katakanaAsHiragana(std::u16string_view text) {
    if (text.empty()) return {};
    const std::wstring source = wide(text);
    const auto map = [&](wchar_t* out, int size) {
        const int count = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_HIRAGANA, source.data(), int(source.size()), out, size,
                                        nullptr, nullptr, 0);
        if (!count) throw std::runtime_error("cannot normalize library text");
        return count;
    };
    const int size = map(nullptr, 0);
    std::u16string out(size_t(size), u'\0');
    map(wide(out.data()), size);
    return out;
}

std::optional<std::u16string> normalizedKc(std::u16string_view text) {
    if (text.empty()) return std::u16string();
    const std::wstring source = wide(text);
    int size = NormalizeString(NormalizationKC, source.data(), int(source.size()), nullptr, 0);
    while (size > 0) {
        std::u16string out(size_t(size), u'\0');
        const int count = NormalizeString(NormalizationKC, source.data(), int(source.size()), wide(out.data()), size);
        if (count > 0) {
            out.resize(size_t(count));
            return out;
        }
        const bool estimateWasTooSmall = GetLastError() == ERROR_INSUFFICIENT_BUFFER;
        if (!estimateWasTooSmall) break;
        size = std::max(-count, size * 2);
    }
    return std::nullopt;
}

bool sameIgnoringCase(const std::filesystem::path& a, const std::filesystem::path& b) {
    return CompareStringOrdinal(a.c_str(), int(a.native().size()), b.c_str(), int(b.native().size()), TRUE) == CSTR_EQUAL;
}

} // namespace camel::platform
