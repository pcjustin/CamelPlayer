// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Home's rows change in place, so the tiles of albums still shown keep their covers while a scan adds albums (OP-R133).
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "ControlPoint/ItemEdits.h"

namespace {

std::vector<int64_t> applied(std::vector<int64_t> ids, const ui::ItemEdits& edits, int* kept = nullptr) {
    for (const auto index : edits.removals) ids.erase(ids.begin() + std::ptrdiff_t(index));
    if (kept) *kept = int(ids.size());
    for (const auto& [index, id] : edits.insertions) ids.insert(ids.begin() + std::ptrdiff_t(index), id);
    return ids;
}

} // namespace

TEST(ItemEdits, TheSameRowNeedsNoEdit) {
    const auto edits = ui::editsBetween({1, 2, 3}, {1, 2, 3});
    EXPECT_TRUE(edits.removals.empty());
    EXPECT_TRUE(edits.insertions.empty());
}

TEST(ItemEdits, AlbumsAddedFirstKeepTheOthers) {
    const std::vector<int64_t> before{1, 2, 3, 4, 5}, after{9, 8, 1, 2, 3};
    const auto edits = ui::editsBetween(before, after);
    int kept = 0;
    EXPECT_EQ(applied(before, edits, &kept), after);
    EXPECT_EQ(kept, 3) << "1, 2 and 3 stay as they were; 4 and 5 leave the row";
    EXPECT_EQ(edits.insertions.size(), 2u);
}

TEST(ItemEdits, AnyChangeEndsInTheNewRow) {
    const std::vector<std::vector<int64_t>> rows{{}, {1}, {1, 2, 3}, {3, 2, 1}, {2, 4, 6, 8}, {5, 1, 4, 2, 3}, {7, 8, 9}};
    for (const auto& before : rows)
        for (const auto& after : rows) EXPECT_EQ(applied(before, ui::editsBetween(before, after)), after);
    int kept = 0;
    applied({1, 2, 3, 4}, ui::editsBetween({1, 2, 3, 4}, {4, 1, 2, 3}), &kept);
    EXPECT_EQ(kept, 3) << "one moved album leaves the three others in place";
}
