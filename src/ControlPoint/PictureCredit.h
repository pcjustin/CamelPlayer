// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <string>

#include <winrt/Microsoft.UI.Xaml.Documents.h>

#include "Server/Api/ServerApi.h"
#include "UiText.h"

namespace ui {

inline bool showPictureCredit(winrt::Microsoft::UI::Xaml::Controls::TextBlock const& credit,
                              const camel::server::ArtistPicture& picture) {
    using namespace winrt::Microsoft::UI::Xaml::Documents;
    credit.Inlines().Clear();
    const bool commons = !picture.chosen && picture.found && picture.source == "commons";
    if (!commons) return false;
    const auto add = [&](const std::string& text, const std::string& link) {
        Run run;
        run.Text(ui::utf8(text));
        if (!link.empty()) {
            try {
                Hyperlink hyperlink;
                hyperlink.NavigateUri(winrt::Windows::Foundation::Uri(ui::utf8(link)));
                hyperlink.Inlines().Append(run);
                credit.Inlines().Append(hyperlink);
                return;
            } catch (const winrt::hresult_error&) {
            }
        }
        credit.Inlines().Append(run);
    };
    if (!picture.author.empty())
        add(winrt::to_string(ui::format(L"Library_PictureBy", {std::wstring(ui::utf8(picture.author))})) + " · ", {});
    if (!picture.license.empty()) {
        add(picture.license, picture.licenseUrl);
        add(" · ", {});
    }
    add("Wikimedia Commons", picture.page);
    return true;
}

} // namespace ui
