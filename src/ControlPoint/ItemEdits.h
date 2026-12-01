// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ui {

// How a row of items by these ids becomes another: `removals` first, each an index of the row as it stands then, then
// `insertions`, each an index of the row being made and the id to put there. The longest run of items that keep their
// order stays untouched, so their containers, and the covers in them, stay as they are.
struct ItemEdits {
    std::vector<uint32_t> removals;
    std::vector<std::pair<uint32_t, int64_t>> insertions;
};

inline ItemEdits editsBetween(const std::vector<int64_t>& before, const std::vector<int64_t>& after) {
    std::unordered_map<int64_t, size_t> placeAfter;
    for (size_t i = 0; i < after.size(); ++i) placeAfter.emplace(after[i], i);
    // The longest increasing run of the old items' places in the new row (patience sorting, with back links).
    std::vector<size_t> ends, previous(before.size(), SIZE_MAX), tails;
    for (size_t i = 0; i < before.size(); ++i) {
        const auto found = placeAfter.find(before[i]);
        if (found == placeAfter.end()) continue;
        const auto at = std::ranges::lower_bound(ends, found->second) - ends.begin();
        if (size_t(at) == ends.size()) {
            ends.push_back(found->second);
            tails.push_back(i);
        } else {
            ends[size_t(at)] = found->second;
            tails[size_t(at)] = i;
        }
        if (at > 0) previous[i] = tails[size_t(at) - 1];
    }
    std::vector<bool> kept(before.size(), false);
    for (size_t i = tails.empty() ? SIZE_MAX : tails.back(); i != SIZE_MAX; i = previous[i]) kept[i] = true;

    ItemEdits edits;
    std::vector<int64_t> row;
    for (size_t i = before.size(); i-- > 0;)
        if (!kept[i]) edits.removals.push_back(uint32_t(i));
    for (size_t i = 0; i < before.size(); ++i)
        if (kept[i]) row.push_back(before[i]);
    for (size_t i = 0; i < after.size(); ++i)
        if (i >= row.size() || row[i] != after[i]) {
            row.insert(row.begin() + std::ptrdiff_t(i), after[i]);
            edits.insertions.emplace_back(uint32_t(i), after[i]);
        }
    return edits;
}

} // namespace ui
