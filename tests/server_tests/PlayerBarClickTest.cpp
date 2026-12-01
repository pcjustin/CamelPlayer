// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A click on any empty part of the playback bar opens or closes the lyrics, as in Roon (OP-R136); its controls keep theirs.
#include <gtest/gtest.h>

#include <vector>

#include "ControlPoint/PlayerBarClick.h"

using ui::BarPart;

TEST(PlayerBarClick, AnEmptyPartOfTheBarTogglesTheLyrics) {
    EXPECT_TRUE(ui::togglesLyrics(std::vector{BarPart::Plain}));                 // the bar's own background
    EXPECT_TRUE(ui::togglesLyrics(std::vector{BarPart::Plain, BarPart::Plain})); // the title or the time, in their panels
}

// The buttons, the position slider, the volume, the title's and artists' links and a notice keep their own action; the
// cover is a button whose click already toggles the lyrics, so the bar does not toggle them a second time.
TEST(PlayerBarClick, AControlKeepsItsOwnAction) {
    EXPECT_FALSE(ui::togglesLyrics(std::vector{BarPart::Plain, BarPart::Control}));
    EXPECT_FALSE(ui::togglesLyrics(std::vector{BarPart::Plain, BarPart::Control, BarPart::Plain})) << "the icon inside a button";
    EXPECT_FALSE(ui::togglesLyrics(std::vector<BarPart>{})) << "nothing named, nothing toggled";
}
