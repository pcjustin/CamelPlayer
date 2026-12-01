// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <windows.h>

#include <algorithm>
#include <vector>

#include "Common/settings/Settings.h"

namespace ui {

inline camel::WindowPlace placeOf(const WINDOWPLACEMENT& placement) {
    const RECT& r = placement.rcNormalPosition;
    const bool maximized = placement.showCmd == SW_SHOWMAXIMIZED ||
                           (placement.showCmd == SW_SHOWMINIMIZED && (placement.flags & WPF_RESTORETOMAXIMIZED) != 0);
    return {.x = r.left, .y = r.top, .width = r.right - r.left, .height = r.bottom - r.top, .maximized = maximized};
}

// Enough of the title bar on one screen's work area to take it by the mouse.
inline bool onAScreen(const camel::WindowPlace& place, const std::vector<RECT>& workAreas) {
    constexpr LONG kTitleBar = 48, kToTake = 120;
    if (place.width <= 0 || place.height <= 0) return false;
    return std::ranges::any_of(workAreas, [&](const RECT& area) {
        const LONG left = std::max<LONG>(place.x, area.left), right = std::min<LONG>(place.x + place.width, area.right);
        const LONG top = std::max<LONG>(place.y, area.top), bottom = std::min<LONG>(place.y + kTitleBar, area.bottom);
        return right - left >= kToTake && bottom - top >= kTitleBar / 2;
    });
}

} // namespace ui
