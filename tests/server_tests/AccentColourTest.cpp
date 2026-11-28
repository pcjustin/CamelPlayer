// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// An accent colour of one's own (OP-R122): kept in the settings, and its shades.
#include <gtest/gtest.h>

#include <cstdlib>

#include "Common/settings/Settings.h"
#include "ControlPoint/AccentShades.h"

using namespace camel;

namespace {

int farthest(ui::Rgb a, ui::Rgb b) {
    return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
}

} // namespace

TEST(AccentColourTest, AColourIsReadAndWrittenAsHex) {
    EXPECT_EQ(ui::parseAccent("#298ECC"), (ui::Rgb{0x29, 0x8E, 0xCC}));
    EXPECT_EQ(ui::parseAccent("#ffffff"), (ui::Rgb{255, 255, 255}));
    for (const char* wrong : {"", "298ECC", "#298ECG", "#298EC", "#298ECC0"}) EXPECT_FALSE(ui::parseAccent(wrong)) << wrong;
    EXPECT_EQ(ui::accentText({0x29, 0x8E, 0xCC}), "#298ECC");
}

// The shades of Windows' own accent on this PC come out within a few steps of Windows' own.
TEST(AccentColourTest, TheShadesOfAWindowsAccentAreCloseToWindowsOwn) {
    const auto shades = ui::accentShades({0x29, 0x8E, 0xCC});
    const ui::Rgb windows[] = {{0x00, 0x2F, 0x4D}, {0x00, 0x47, 0x73}, {0x00, 0x5F, 0x99}, {0x29, 0x8E, 0xCC},
                               {0x59, 0xC0, 0xFF}, {0x80, 0xCE, 0xFF}, {0xB3, 0xE2, 0xFF}};
    for (size_t i = 0; i < shades.size(); ++i) EXPECT_LE(farthest(shades[i], windows[i]), 40) << ui::accentText(shades[i]);
    for (size_t i = 1; i < shades.size(); ++i) {
        const auto sum = [](ui::Rgb c) { return c.r + c.g + c.b; };
        EXPECT_GT(sum(shades[i]), sum(shades[i - 1])) << "each shade lighter than the one before";
    }
}

// A colour is taken as it is: white stays white where a lighter shade is used, black black where a darker one is, and
// a grey stays grey.
TEST(AccentColourTest, WhiteBlackAndGreyKeepTheirOwnShades) {
    const auto white = ui::accentShades({255, 255, 255});
    for (size_t i = 3; i < 7; ++i) EXPECT_EQ(white[i], (ui::Rgb{255, 255, 255}));
    EXPECT_LT(white[2].r, 255) << "its darker shades are greys";
    const auto black = ui::accentShades({0, 0, 0});
    for (size_t i = 0; i < 4; ++i) EXPECT_EQ(black[i], (ui::Rgb{0, 0, 0}));
    for (const auto& c : ui::accentShades({128, 128, 128})) EXPECT_TRUE(c.r == c.g && c.g == c.b) << ui::accentText(c);
}

// The accent is this computer's own, as the theme is: kept in its settings, by a Control point too, and Reset interface
// goes back to Windows' accent.
TEST(AccentColourTest, TheAccentIsAnInterfaceSettingOfThisComputer) {
    Settings s;
    EXPECT_TRUE(s.accentColor.empty()) << "Windows' accent by default";
    s.accentColor = "#FFFFFF";
    EXPECT_EQ(fromJson(toJson(s)).accentColor, "#FFFFFF");
    EXPECT_EQ(resetPlayback(s).accentColor, "#FFFFFF");
    EXPECT_TRUE(resetInterface(s).accentColor.empty());
    Settings server;
    server.accentColor = "#E81123";
    copyComputerSettings(s, server);
    EXPECT_EQ(server.accentColor, "#FFFFFF");
}
