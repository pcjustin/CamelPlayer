// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include "ControlPoint/CoverMosaic.h"

namespace {

std::vector<int64_t> shown(const std::vector<int64_t>& covers) {
    std::vector<int64_t> out;
    out.reserve(ui::kMosaicCovers);
    for (size_t place = 0; place < ui::kMosaicCovers; ++place) out.push_back(ui::coverAt(covers, place));
    return out;
}

} // namespace

TEST(CoverMosaic, FourCoversMakeAMosaicAndFewerShowTheFirstAlone) {
    EXPECT_EQ(shown({7, 8, 9, 10}), (std::vector<int64_t>{7, 8, 9, 10}));
    EXPECT_EQ(shown({7, 8, 9, 10, 11}), (std::vector<int64_t>{7, 8, 9, 10}));
    EXPECT_EQ(shown({7, 8, 9}), (std::vector<int64_t>{7, 0, 0, 0}));
    EXPECT_EQ(shown({7}), (std::vector<int64_t>{7, 0, 0, 0}));
    EXPECT_EQ(shown({}), (std::vector<int64_t>{0, 0, 0, 0}));
    EXPECT_TRUE(ui::showsMosaic({7, 8, 9, 10}));
    EXPECT_FALSE(ui::showsMosaic({7, 8, 9}));
}
