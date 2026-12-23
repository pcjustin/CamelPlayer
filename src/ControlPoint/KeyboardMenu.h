// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>

namespace ui {

inline winrt::Microsoft::UI::Xaml::UIElement focusedRow(winrt::Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const& e) {
    const auto row = e.OriginalSource().try_as<winrt::Microsoft::UI::Xaml::Controls::Primitives::SelectorItem>();
    return row ? row.ContentTemplateRoot().try_as<winrt::Microsoft::UI::Xaml::UIElement>() : nullptr;
}

} // namespace ui
