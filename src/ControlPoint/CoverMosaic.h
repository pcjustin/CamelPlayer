// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ui {

constexpr size_t kMosaicCovers = 4;

inline bool showsMosaic(const std::vector<int64_t>& covers) {
    return covers.size() >= kMosaicCovers;
}

inline int64_t coverAt(const std::vector<int64_t>& covers, size_t place) {
    const size_t shown = showsMosaic(covers) ? kMosaicCovers : 1;
    return place < shown && place < covers.size() ? covers[place] : 0;
}

} // namespace ui
