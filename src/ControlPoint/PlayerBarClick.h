// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace ui {

// What an element of the playback bar is to a click: a control with an action of its own (a button, the cover among them,
// the position slider, the volume, a link, a notice) or a plain part (the bar, a panel, a text, a badge).
enum class BarPart : uint8_t { Plain, Control };

inline bool togglesNowPlaying(std::span<const BarPart> parts) {
    return !parts.empty() && std::ranges::none_of(parts, [](BarPart part) { return part == BarPart::Control; });
}

} // namespace ui
