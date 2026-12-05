// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <optional>
#include <utility>
#include <vector>

namespace ui {

// The page a navigation item opened, taken from the pages Back would go through, which are then left: what a click on
// the item already selected returns to (OP-R164). Nothing when no page was opened over it.
template <class Page> std::optional<Page> backToStart(std::vector<Page>& back) {
    if (back.empty()) return std::nullopt;
    auto start = std::move(back.front());
    back.clear();
    return start;
}

} // namespace ui
