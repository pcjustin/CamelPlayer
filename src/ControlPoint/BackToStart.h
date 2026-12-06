// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <optional>
#include <utility>
#include <vector>

namespace ui {

template <class Page> std::optional<Page> backToStart(std::vector<Page>& back) {
    if (back.empty()) return std::nullopt;
    auto start = std::move(back.front());
    back.clear();
    return start;
}

} // namespace ui
