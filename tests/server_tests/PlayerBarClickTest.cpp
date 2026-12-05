// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <vector>

#include "ControlPoint/PlayerBarClick.h"

using ui::BarPart;

TEST(PlayerBarClick, AnEmptyPartOfTheBarTogglesTheNowPlayingView) {
    EXPECT_TRUE(ui::togglesNowPlaying(std::vector{BarPart::Plain}));
    EXPECT_TRUE(ui::togglesNowPlaying(std::vector{BarPart::Plain, BarPart::Plain}));
}

TEST(PlayerBarClick, AControlKeepsItsOwnAction) {
    EXPECT_FALSE(ui::togglesNowPlaying(std::vector{BarPart::Plain, BarPart::Control}));
    EXPECT_FALSE(ui::togglesNowPlaying(std::vector{BarPart::Plain, BarPart::Control, BarPart::Plain}))
        << "the icon inside a button";
    EXPECT_FALSE(ui::togglesNowPlaying(std::vector<BarPart>{})) << "nothing named, nothing toggled";
}
