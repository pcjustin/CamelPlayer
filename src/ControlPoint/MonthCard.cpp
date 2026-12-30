// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "pch.h"

#include "MonthCard.h"

#include "CoverMosaic.h"
#include "UiText.h"

namespace ui {
namespace {

winrt::hstring monthName(const std::string& start, winrt::hstring const& language) {
    int year = 0, month = 0;
    if (sscanf_s(start.c_str(), "%d-%d", &year, &month) != 2) return utf8(start);
    SYSTEMTIME date{};
    date.wYear = WORD(year);
    date.wMonth = WORD(month);
    date.wDay = 1;
    wchar_t text[80];
    const int written = GetDateFormatEx(language.c_str(), DATE_YEARMONTH | LOCALE_NOUSEROVERRIDE, &date, nullptr, text,
                                        int(std::size(text)), nullptr);
    return written ? winrt::hstring(text) : utf8(start);
}

int64_t identityOf(const camel::server::PlayedMonth& month) {
    std::string shown = month.start;
    for (const auto cover : month.covers) shown += ":" + std::to_string(cover);
    return int64_t(std::hash<std::string>{}(shown) >> 1) + 1;
}

} // namespace

std::vector<BrowseRow> monthRows(const std::vector<camel::server::PlayedMonth>& months) {
    std::vector<BrowseRow> rows;
    if (months.empty()) return rows;
    const auto language = textLanguage();
    for (const auto& month : months) {
        BrowseRow row;
        row.id = identityOf(month);
        row.title = monthName(month.start, language);
        row.subtitle = counted(L"Library_Tracks", month.tracks);
        row.month = month.start;
        row.covers = month.covers;
        rows.push_back(std::move(row));
    }
    return rows;
}

int64_t albumShownBy(winrt::Microsoft::UI::Xaml::Controls::Image const& image, const BrowseRow& row) {
    if (row.month.empty()) return row.id;
    const auto place = winrt::unbox_value_or<winrt::hstring>(image.Tag(), L"0");
    return coverAt(row.covers, std::stoul(std::wstring(place)));
}

} // namespace ui
