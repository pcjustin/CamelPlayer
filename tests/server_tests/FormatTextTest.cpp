// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include "ControlPoint/FormatText.h"

TEST(FormatText, AGainOfAnySizeIsWritten) {
    EXPECT_EQ(ui::decibels(-7.3, 2), L"-7.30 dB");
    EXPECT_EQ(ui::decibels(2.0, 1), L"+2.0 dB");
    EXPECT_EQ(ui::peak(0.988553), L"0.988553");
    EXPECT_EQ(ui::decibels(1e300, 2).size(), 308u);
    EXPECT_EQ(ui::peak(-1e300).size(), 309u);
}
