// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// An accent colour of one's own (OP-R122): kept in the settings, and its shades.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>

#include "Common/settings/Settings.h"
#include "ControlPoint/AccentShades.h"

using namespace camel;

namespace {

int farthest(ui::Rgb a, ui::Rgb b) {
    return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
}

// WCAG's contrast ratio of two colours.
double contrast(ui::Rgb a, ui::Rgb b) {
    const auto luminance = [](ui::Rgb c) {
        const auto channel = [](uint8_t v) {
            const double x = v / 255.0;
            return x <= 0.03928 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b);
    };
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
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

// The text on a control filled with the accent reads at 4.5:1 or more against the shade that fills it, in both themes,
// for every preset and for colours of one's own as light or dark as they come; the accent itself is left as chosen.
TEST(AccentColourTest, TextOnTheAccentReadsWhateverTheColour) {
    const ui::Rgb accents[] = {{0xFF, 0xFF, 0xFF}, {0x00, 0x78, 0xD4}, {0x03, 0x83, 0x87}, {0x10, 0x7C, 0x10}, {0xFF, 0xB9, 0x00},
                               {0xF7, 0x63, 0x0C}, {0xE8, 0x11, 0x23}, {0xE3, 0x00, 0x8C}, {0x87, 0x64, 0xB8}, {0x76, 0x76, 0x76},
                               {0x00, 0x00, 0x00}, {0xFF, 0xFF, 0x99}, {0x20, 0x10, 0x40}, {0x80, 0x80, 0x80}};
    for (const auto accent : accents) {
        const auto shades = ui::accentShades(accent);
        EXPECT_GE(contrast(ui::textOnAccent(accent, false), shades[2]), 4.5) << ui::accentText(accent) << " light";
        EXPECT_GE(contrast(ui::textOnAccent(accent, true), shades[5]), 4.5) << ui::accentText(accent) << " dark";
    }
    EXPECT_EQ(ui::textOnAccent({0x00, 0x78, 0xD4}, false), (ui::Rgb{255, 255, 255})) << "WinUI's own where it reads";
    EXPECT_EQ(ui::textOnAccent({0x00, 0x78, 0xD4}, true), (ui::Rgb{0, 0, 0}));
}

// The played part of the position bar is told from the rest in every theme, whatever the accent; the presets keep
// WinUI's own shade but for white in the light theme, whose shade is nearly the rest's grey.
TEST(AccentColourTest, ThePlayedPartIsToldFromTheRest) {
    const ui::Rgb presets[] = {{0xFF, 0xFF, 0xFF}, {0x00, 0x78, 0xD4}, {0x03, 0x83, 0x87}, {0x10, 0x7C, 0x10}, {0xFF, 0xB9, 0x00},
                               {0xF7, 0x63, 0x0C}, {0xE8, 0x11, 0x23}, {0xE3, 0x00, 0x8C}, {0x87, 0x64, 0xB8}, {0x76, 0x76, 0x76}};
    const struct {
        ui::Rgb rest;
        bool dark;
    } themes[] = {{{0x86, 0x86, 0x86}, false}, {{0x9A, 0x9A, 0x9A}, true}, {{0x8B, 0x8B, 0x8B}, true}};
    for (const auto& [rest, dark] : themes) {
        for (const auto accent : presets) {
            const auto played = ui::playedBeside(rest, accent, dark);
            EXPECT_GE(farthest(played, rest), 32) << ui::accentText(accent);
            if (dark || accent != presets[0]) EXPECT_EQ(played, ui::accentShades(accent)[dark ? 5 : 2]) << ui::accentText(accent);
        }
        for (int v = 0; v < 256; ++v) {
            const ui::Rgb grey{uint8_t(v), uint8_t(v), uint8_t(v)};
            EXPECT_GE(farthest(ui::playedBeside(rest, grey, dark), rest), 32) << v;
        }
    }
    EXPECT_EQ(ui::playedBeside(themes[0].rest, presets[0], false), ui::accentShades(presets[0])[0]);
}
