// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include "ControlPoint/RowArtwork.h"

// A row's artwork is read again only when its placeholder is filled, which raises every property at once (""): a heart,
// the playing mark or a folder opening changes the row but not its cover.
TEST(RowArtwork, OnlyAFilledRowReadsItsArtworkAgain) {
    EXPECT_TRUE(ui::changesRowArtwork(L""));
    for (const auto* property :
         {L"IsFavorite", L"FavoriteGlyph", L"ShowsNumber", L"IsPlaying", L"IsNotPlaying", L"PlayingGlyph", L"ChevronGlyph"})
        EXPECT_FALSE(ui::changesRowArtwork(property)) << std::wstring(property).size();
}

// A scan refills the rows shown with each new state of the library: a row asking for the artwork its image already shows,
// or is already reading, keeps it rather than going blank and reading it again, which flickered every cover on screen
// and, while a large scan kept the library busy, could restart a slow read for ever (OP-R133).
TEST(RowArtwork, ARowAskingForTheSameArtworkKeepsIt) {
    using camel::server::ArtworkKind;
    const ui::RowArtwork album{ArtworkKind::Album, 7, {}};
    EXPECT_TRUE(ui::keepsArtwork(album, album));
    EXPECT_FALSE(ui::keepsArtwork(album, ui::RowArtwork{ArtworkKind::Album, 8, {}})) << "another album took the place";
    EXPECT_FALSE(ui::keepsArtwork(album, ui::RowArtwork{ArtworkKind::Folder, 7, {}}));
    EXPECT_FALSE(ui::keepsArtwork(ui::RowArtwork{ArtworkKind::Artist, 0, "Amy"}, ui::RowArtwork{ArtworkKind::Artist, 0, "Bea"}));
    EXPECT_FALSE(ui::keepsArtwork(std::nullopt, album)) << "an image not asked for anything yet";
    EXPECT_FALSE(ui::keepsArtwork(album, std::nullopt)) << "a row without artwork clears it";
}
