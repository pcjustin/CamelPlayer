// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "Common/settings/Settings.h"
#include "Server/Api/ServerApi.h"

using namespace camel;

namespace {

LibraryOrder byArtistDescendingAndTracksByDuration() {
    return {.albums = AlbumOrder::Artist, .albumsDescending = true, .tracks = TrackOrder::Duration, .tracksDescending = true};
}

} // namespace

TEST(LibraryOrderTest, StartsByTitleAscending) {
    const Settings s;
    EXPECT_EQ(s.libraryOrder.albums, AlbumOrder::Title);
    EXPECT_FALSE(s.libraryOrder.albumsDescending);
    EXPECT_EQ(s.libraryOrder.tracks, TrackOrder::Title);
    EXPECT_FALSE(s.libraryOrder.tracksDescending);
}

TEST(LibraryOrderTest, IsKeptInTheSettingsFile) {
    Settings s;
    s.libraryOrder = byArtistDescendingAndTracksByDuration();
    EXPECT_EQ(fromJson(toJson(s)).libraryOrder, byArtistDescendingAndTracksByDuration());
}

TEST(LibraryOrderTest, AFileWithoutItOrWithAnUnknownOrderStartsByTitle) {
    auto j = nlohmann::json::parse(toJson(Settings{}));
    j.erase("libraryOrder");
    EXPECT_EQ(fromJson(j.dump()).libraryOrder, LibraryOrder{});
    j["libraryOrder"] = {{"albums", "mood"}, {"albumsDescending", "yes"}, {"tracks", 3}};
    EXPECT_EQ(fromJson(j.dump()).libraryOrder, LibraryOrder{});
}

TEST(LibraryOrderTest, IsThisComputersOwnAndGoesWithResetInterface) {
    Settings s;
    s.libraryOrder = byArtistDescendingAndTracksByDuration();
    EXPECT_EQ(resetPlayback(s).libraryOrder, byArtistDescendingAndTracksByDuration());
    EXPECT_EQ(resetInterface(s).libraryOrder, LibraryOrder{});
    Settings server;
    copyComputerSettings(s, server);
    EXPECT_EQ(server.libraryOrder, byArtistDescendingAndTracksByDuration());
}

TEST(LibraryOrderTest, TravelsToAControlPoint) {
    Settings s;
    s.libraryOrder = byArtistDescendingAndTracksByDuration();
    EXPECT_EQ(server::settingsDto(s).libraryOrder, byArtistDescendingAndTracksByDuration());
    EXPECT_EQ(server::nativeSettings(server::settingsDto(s)).libraryOrder, byArtistDescendingAndTracksByDuration());
}
