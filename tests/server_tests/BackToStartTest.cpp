// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ControlPoint/BackToStart.h"

TEST(BackToStart, ReturnsToThePageTheNavigationItemOpened) {
    std::vector<std::string> back{"albums", "album", "artist"};
    EXPECT_EQ(ui::backToStart(back), "albums");
    EXPECT_TRUE(back.empty()) << "Back has nowhere left to go";
}

TEST(BackToStart, NothingWhenNoPageWasOpenedOverIt) {
    std::vector<std::string> back;
    EXPECT_FALSE(ui::backToStart(back).has_value());
}
