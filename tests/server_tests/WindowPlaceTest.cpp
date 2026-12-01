// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The main window opens where it was closed.
#include <gtest/gtest.h>

#include "Common/settings/Settings.h"
#include "ControlPoint/WindowPlace.h"

using namespace camel;

// The place is this computer's own, as the theme is: kept, by a Control point too, and Reset interface goes back to
// starting maximized.
TEST(WindowPlaceTest, ThePlaceIsAnInterfaceSettingOfThisComputer) {
    Settings s;
    EXPECT_FALSE(s.window) << "maximized on the main monitor until the window first closes";
    s.window = WindowPlace{.x = -1500, .y = 120, .width = 1180, .height = 780, .maximized = true};
    EXPECT_EQ(fromJson(toJson(s)).window, s.window);
    EXPECT_EQ(resetPlayback(s).window, s.window);
    EXPECT_FALSE(resetInterface(s).window);
    Settings server;
    server.window = WindowPlace{.x = 0, .y = 0, .width = 900, .height = 700};
    copyComputerSettings(s, server);
    EXPECT_EQ(server.window, s.window);
}

TEST(WindowPlaceTest, AWindowClosedMinimizedOrMaximizedKeepsItsRestoredPlace) {
    WINDOWPLACEMENT normal{.length = sizeof(WINDOWPLACEMENT), .showCmd = SW_SHOWNORMAL};
    normal.rcNormalPosition = {100, 50, 1280, 830};
    EXPECT_EQ(ui::placeOf(normal), (WindowPlace{.x = 100, .y = 50, .width = 1180, .height = 780, .maximized = false}));
    WINDOWPLACEMENT maximized = normal;
    maximized.showCmd = SW_SHOWMAXIMIZED;
    EXPECT_TRUE(ui::placeOf(maximized).maximized);
    WINDOWPLACEMENT minimized = normal;
    minimized.showCmd = SW_SHOWMINIMIZED;
    EXPECT_FALSE(ui::placeOf(minimized).maximized);
    minimized.flags = WPF_RESTORETOMAXIMIZED;
    EXPECT_TRUE(ui::placeOf(minimized).maximized) << "minimized from maximized opens maximized";
}

// A place on a monitor no longer connected, or one whose title bar is off every screen, is left for the main monitor.
TEST(WindowPlaceTest, APlaceOffEveryScreenIsNotUsed) {
    const std::vector<RECT> twoScreens{{0, 0, 1920, 1040}, {-1920, 0, 0, 1040}};
    const std::vector<RECT> oneScreen{{0, 0, 1920, 1040}};
    const WindowPlace onTheLeft{.x = -1500, .y = 120, .width = 1180, .height = 780};
    EXPECT_TRUE(ui::onAScreen(onTheLeft, twoScreens));
    EXPECT_FALSE(ui::onAScreen(onTheLeft, oneScreen)) << "the left monitor was disconnected";
    EXPECT_TRUE(ui::onAScreen({.x = 1700, .y = 900, .width = 1180, .height = 780}, oneScreen))
        << "partly off the screen with its title bar to take";
    EXPECT_FALSE(ui::onAScreen({.x = 1880, .y = 300, .width = 1180, .height = 780}, oneScreen))
        << "only a sliver of its title bar left";
    EXPECT_FALSE(ui::onAScreen({.x = 300, .y = -400, .width = 1180, .height = 780}, oneScreen)) << "title bar above the top";
    EXPECT_FALSE(ui::onAScreen({.x = 100, .y = 100, .width = 0, .height = 0}, oneScreen));
}
