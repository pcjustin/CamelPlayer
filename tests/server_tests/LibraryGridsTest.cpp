// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A list or a grid on the Folders, Artists and Composers pages (OP-R121).
#include <gtest/gtest.h>

#include "Common/settings/Settings.h"
#include "ControlPoint/GridPages.h"

using namespace camel;

// Each page's choice is this computer's own, as the folder tree is: kept, by a Control point too, and Reset interface
// returns every page to its list.
TEST(LibraryGridsTest, EachPageKeepsItsOwnChoice) {
    Settings s;
    EXPECT_FALSE(s.folderGrid || s.artistGrid || s.composerGrid) << "lists by default";
    s.artistGrid = true;
    s.composerGrid = true;
    const auto read = fromJson(toJson(s));
    EXPECT_FALSE(read.folderGrid);
    EXPECT_TRUE(read.artistGrid);
    EXPECT_TRUE(read.composerGrid);
    s.folderGrid = true;
    EXPECT_TRUE(resetPlayback(s).folderGrid);
    const auto reset = resetInterface(s);
    EXPECT_FALSE(reset.folderGrid || reset.artistGrid || reset.composerGrid);
    Settings server;
    copyComputerSettings(s, server);
    EXPECT_TRUE(server.folderGrid && server.artistGrid && server.composerGrid);
}

TEST(LibraryGridsTest, OnlyTheWholeFoldersArtistsAndComposersPagesTakeAGrid) {
    using ui::GridPage;
    const ui::PageKind folders{.folders = true}, artists{.artists = true}, composers{.composers = true};
    EXPECT_EQ(ui::gridPageOf(folders), GridPage::Folders);
    EXPECT_EQ(ui::gridPageOf(artists), GridPage::Artists);
    EXPECT_EQ(ui::gridPageOf(composers), GridPage::Composers);
    EXPECT_EQ(ui::gridPageOf({.folders = true, .tree = true}), GridPage::None) << "the tree is a view of its own";
    EXPECT_EQ(ui::gridPageOf({.artists = true, .other = true}), GridPage::None) << "a list of artists from elsewhere";
    EXPECT_EQ(ui::gridPageOf({}), GridPage::None) << "Genres, Years, Tracks and the rest";
    EXPECT_TRUE(ui::showsGrid(false, true, false, GridPage::Artists));
    EXPECT_FALSE(ui::showsGrid(false, true, false, GridPage::Composers));
    EXPECT_FALSE(ui::showsGrid(true, true, true, GridPage::None));
}
