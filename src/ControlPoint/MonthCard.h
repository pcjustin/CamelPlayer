// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "BrowseItem.h"
#include "Server/Library/LibraryViews.h"

namespace ui {

std::vector<BrowseRow> monthRows(const std::vector<camel::server::PlayedMonth>& months);
int64_t albumShownBy(winrt::Microsoft::UI::Xaml::Controls::Image const& image, const BrowseRow& row);

} // namespace ui
