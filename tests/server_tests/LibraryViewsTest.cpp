// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <random>
#include <thread>
#include <tuple>

#include "Common/platform/Threads.h"
#include "ControlPoint/FolderTrail.h"
#include "ControlPoint/TreeReads.h"
#include "Server/Library/LibraryText.h"
#include "Server/Library/LibraryViews.h"
#include "Server/Library/PlayStatistics.h"
#include "TestUtil.h"

using namespace camel::server;

namespace {

void spelledHere([[maybe_unused]] sqlite::Database& db) {
#if !defined(_WIN32)
    for (const char* table : {"roots", "folders", "files"})
        db.exec(std::string("UPDATE ") + table + " SET path=replace(substr(path,3),'\\','/') WHERE path GLOB '?:*'");
#endif
}

class LibraryViewsTest : public ::testing::Test {
protected:
    std::filesystem::path dir;
    std::unique_ptr<LibraryStore> store;

    // Root 1 (online): folder 1 ─ 2 "a" (album 1 "Beta", 2020, two discs) and 3 "b" (album 2 "Alpha", 2022).
    // Album 3 "Gamma" has only an unavailable track; root 2 is offline.
    void SetUp() override {
        dir = testutil::tempDir() / "library-views" /
              (std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + "-" +
               std::to_string(camel::platform::processId()) + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir);
        store = std::make_unique<LibraryStore>(dir);
        store
            ->write([](sqlite::Database& db) {
                db.exec(R"sql(
INSERT INTO roots(id,path,added,online) VALUES(1,'c:\m',0,1),(2,'d:\off',0,0);
INSERT INTO folders(id,root_id,parent_id,path) VALUES(1,1,NULL,'c:\m'),(2,1,1,'c:\m\a'),(3,1,1,'c:\m\b'),(4,2,NULL,'d:\off');
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES
 (1,2,1,'c:\m\a\1.flac','audio',1,1,1),(2,2,1,'c:\m\a\2.flac','audio',1,1,1),(3,2,1,'c:\m\a\3.flac','audio',1,1,1),
 (4,3,1,'c:\m\b\1.flac','audio',1,1,1),(5,3,1,'c:\m\b\gone.flac','audio',1,1,0),(6,4,2,'d:\off\1.flac','audio',1,1,1);
INSERT INTO albums(id,folder_id,grouping_key,title,album_artist,year,added,sort_key) VALUES
 (1,2,'a','Beta','Zed',2020,10,CAST('beta' AS BLOB)),(2,3,'b','Alpha','Amy',2022,20,CAST('alpha' AS BLOB)),
 (3,3,'c','Gamma','Amy',2021,30,CAST('gamma' AS BLOB)),(4,4,'d','Offline','Amy',2019,40,CAST('offline' AS BLOB));
INSERT INTO tracks(id,file_id,album_id,title,artist,album,composer,genre,year,disc_number,track_number,format,sample_rate,total_frames,title_sort,artist_sort,album_sort) VALUES
 (1,1,1,'Song C','Zed','Beta','Bach','Rock',2020,1,2,'flac',1000,30000,CAST('song c' AS BLOB),CAST('zed' AS BLOB),CAST('beta' AS BLOB)),
 (2,2,1,'Song A','Zed','Beta','Bach','Rock',2020,1,1,'flac',1000,10000,CAST('song a' AS BLOB),CAST('zed' AS BLOB),CAST('beta' AS BLOB)),
 (3,3,1,'Song B','Amy & Zed','Beta','','Jazz',2020,2,1,'flac',1000,20000,CAST('song b' AS BLOB),CAST('amy' AS BLOB),CAST('beta' AS BLOB)),
 (4,4,2,'Song D','Amy','Alpha','','Jazz',2022,1,1,'mp3',1000,40000,CAST('song d' AS BLOB),CAST('amy' AS BLOB),CAST('alpha' AS BLOB)),
 (5,5,3,'Song E','Amy','Gamma','','Jazz',2021,1,1,'flac',1000,5000,CAST('song e' AS BLOB),CAST('amy' AS BLOB),CAST('gamma' AS BLOB)),
 (6,6,4,'Song F','Amy','Offline','','Jazz',2019,1,1,'flac',1000,5000,CAST('song f' AS BLOB),CAST('amy' AS BLOB),CAST('offline' AS BLOB));
INSERT INTO track_values(track_id,field,position,value,value_norm,sort_key) VALUES
 (3,'artist',0,'Amy','amy',CAST('amy' AS BLOB)),(3,'artist',1,'Zed','zed',CAST('zed' AS BLOB));
)sql");
                spelledHere(db);
            })
            .get();
    }

    std::vector<std::string> titles(const LibraryAlbumPage& page) {
        std::vector<std::string> out;
        out.reserve(page.albums.size());
        for (const auto& a : page.albums) out.push_back(a.title);
        return out;
    }
    std::vector<int64_t> ids(const LibraryTrackRowPage& page) {
        std::vector<int64_t> out;
        out.reserve(page.tracks.size());
        for (const auto& t : page.tracks) out.push_back(t.id);
        return out;
    }
};

TEST_F(LibraryViewsTest, RecentlyPlayedAlbumsFollowTheLatestPlayAndHideUnavailableOnes) {
    EXPECT_EQ(recentlyPlayedAlbums(*store, 0, 10).total, 0);
    store
        ->write([](sqlite::Database& db) {
            db.exec("INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES"
                    "(1,100,480,1000,1),(4,200,480,1000,1),(2,300,480,1000,1)," // Beta, Alpha, then Beta again
                    "(5,400,480,1000,1),(6,500,480,1000,1)");                   // unavailable and offline
        })
        .get();
    const auto page = recentlyPlayedAlbums(*store, 0, 10);
    EXPECT_EQ(page.total, 2);
    EXPECT_EQ(titles(page), (std::vector<std::string>{"Beta", "Alpha"}));
    EXPECT_EQ(page.albums[0].tracks, 3);
    EXPECT_EQ(titles(recentlyPlayedAlbums(*store, 1, 10)), (std::vector<std::string>{"Alpha"}));
}

TEST_F(LibraryViewsTest, TheAlbumWallListsVisibleAlbumsInEachSortOrder) {
    const auto byTitle = browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 50);
    EXPECT_EQ(byTitle.total, 2); // Gamma has no available track and Offline sits on an offline root
    EXPECT_EQ(titles(byTitle), (std::vector<std::string>{"Alpha", "Beta"}));
    const auto& beta = byTitle.albums[1];
    EXPECT_EQ(beta.artist, "Zed");
    EXPECT_EQ(beta.tracks, 3);
    EXPECT_EQ(beta.discs, 2);
    EXPECT_EQ(beta.durationMs, 60000);
    EXPECT_EQ(beta.year, 2020);
    EXPECT_EQ(beta.folder, 2);
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Artist, std::nullopt, 0, 50)), (std::vector<std::string>{"Alpha", "Beta"}));
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Year, std::nullopt, 0, 50)), (std::vector<std::string>{"Alpha", "Beta"}));
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Added, std::nullopt, 0, 50)), (std::vector<std::string>{"Alpha", "Beta"}));
    const auto second = browseAlbums(*store, AlbumSort::Title, std::nullopt, 1, 1);
    EXPECT_EQ(second.total, 2);
    EXPECT_EQ(titles(second), (std::vector<std::string>{"Beta"}));
    EXPECT_TRUE(browseAlbums(*store, AlbumSort::Title, std::nullopt, 5, 10).albums.empty());
    EXPECT_THROW(browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 0), std::invalid_argument);
}

// Each of the four orders reverses whole, Go to playing following it.
TEST_F(LibraryViewsTest, TheAlbumWallReversesEachOfItsOrders) {
    for (const auto sort : {AlbumSort::Title, AlbumSort::Artist, AlbumSort::Year, AlbumSort::Added}) {
        auto up = titles(browseAlbums(*store, sort, std::nullopt, 0, 50));
        std::ranges::reverse(up);
        EXPECT_EQ(titles(browseAlbums(*store, sort, std::nullopt, 0, 50, std::nullopt, {}, true)), up) << int(sort);
        EXPECT_EQ(titles(browseAlbums(*store, sort, std::nullopt, 1, 1, std::nullopt, {}, true)),
                  std::vector<std::string>{up[1]});
    }
    const auto alpha = browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 1).albums.at(0).id;
    EXPECT_EQ(albumPosition(*store, AlbumSort::Title, std::nullopt, false, alpha), 0);
    EXPECT_EQ(albumPosition(*store, AlbumSort::Title, std::nullopt, false, alpha, {}, true), 1);
}

TEST_F(LibraryViewsTest, GroupFiltersNarrowTheAlbumWall) {
    const auto zed = browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Artist, "Zed"}, 0, 50);
    EXPECT_EQ(titles(zed), (std::vector<std::string>{"Beta"}));
    EXPECT_EQ(zed.albums[0].tracks, 3); // two by the artist column, one by its multivalue row
    const auto amy = browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Artist, "Amy"}, 0, 50);
    EXPECT_EQ(titles(amy), (std::vector<std::string>{"Alpha", "Beta"}));
    EXPECT_EQ(amy.albums[1].tracks, 1);
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Year, "2022"}, 0, 50)),
              (std::vector<std::string>{"Alpha"}));
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Genre, "Rock"}, 0, 50)),
              (std::vector<std::string>{"Beta"}));
    EXPECT_EQ(browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Artist, "O'Neil"}, 0, 50).total, 0);
    EXPECT_THROW(browseAlbums(*store, AlbumSort::Title, LibraryGroupFilter{LibraryGroupField::Year, "20x"}, 0, 50),
                 std::invalid_argument);
}

TEST_F(LibraryViewsTest, AnArtistPageListsTheirSongsTheirAlbumsAndTheirAppearances) {
    store->write([](sqlite::Database& db) { db.exec("INSERT INTO stats(file_id,play_count) VALUES(4,3)"); }).get();
    const LibraryGroupFilter amy{LibraryGroupField::Artist, "Amy"};
    const auto page = artistPage(*store, amy, 10, 50);
    EXPECT_EQ(page.tracks, 2);
    ASSERT_EQ(page.songs.size(), 2U);
    EXPECT_EQ(page.songs[0].id, 4); // played, before the older unplayed one
    EXPECT_EQ(page.songs[1].id, 3);
    EXPECT_EQ(titles(page.albums), (std::vector<std::string>{"Alpha"})); // Gamma and Offline are not visible
    EXPECT_EQ(titles(page.appearances), (std::vector<std::string>{"Beta"}));
    EXPECT_EQ(artistPage(*store, amy, 1, 50).songs.size(), 1U);

    const auto zed = artistPage(*store, LibraryGroupFilter{LibraryGroupField::Artist, "Zed"}, 10, 50);
    EXPECT_EQ(zed.tracks, 3);
    EXPECT_EQ(titles(zed.albums), (std::vector<std::string>{"Beta"}));
    EXPECT_EQ(zed.appearances.total, 0);
    const auto bach = artistPage(*store, LibraryGroupFilter{LibraryGroupField::Composer, "Bach"}, 10, 50);
    EXPECT_EQ(bach.tracks, 2);
    EXPECT_EQ(bach.albums.total, 0);
    EXPECT_EQ(titles(bach.appearances), (std::vector<std::string>{"Beta"}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Title, false, amy, 0, 50)), (std::vector<int64_t>{3, 4}));
}

// Its songs and both album rows are one state of the library, the one its revision names.
TEST_F(LibraryViewsTest, AnArtistPageIsReadFromOneStateOfTheLibrary) {
    std::atomic<bool> done{false};
    std::thread writer([&] {
        while (!done) store->write([](sqlite::Database& db) { db.exec("UPDATE library_revision SET value=value+1"); }).get();
    });
    int mixed = 0;
    for (int i = 0; i < 50; ++i) {
        const auto page = artistPage(*store, LibraryGroupFilter{LibraryGroupField::Artist, "Amy"}, 10, 50);
        if (page.albums.revision != page.revision || page.appearances.revision != page.revision) ++mixed;
    }
    done = true;
    writer.join();
    EXPECT_EQ(mixed, 0);
}

TEST_F(LibraryViewsTest, AlbumArtistsCreditEachOfTheirNames) {
    store->write([](sqlite::Database& db) { db.exec("UPDATE albums SET album_artist='Amy, Zed' WHERE id=1"); }).get();
    const auto own = [&](const std::string& name) {
        return titles(browseAlbums(*store, AlbumSort::Title,
                                   LibraryGroupFilter{LibraryGroupField::Artist, name, LibraryAlbumRole::Own}, 0, 50));
    };
    EXPECT_EQ(own("Amy"), (std::vector<std::string>{"Alpha", "Beta"}));
    EXPECT_EQ(own("Zed"), (std::vector<std::string>{"Beta"}));
    EXPECT_TRUE(own("Am").empty());
    EXPECT_EQ(artistPage(*store, LibraryGroupFilter{LibraryGroupField::Artist, "Amy"}, 10, 50).appearances.total, 0);
}

TEST_F(LibraryViewsTest, GroupsCountAlbumsAndTracksAndCreditEveryArtist) {
    const auto artists = browseGroups(*store, LibraryGroupField::Artist, false, 0, 50);
    ASSERT_EQ(artists.total, 2);
    EXPECT_EQ(artists.groups[0].name, "Amy");
    EXPECT_EQ(artists.groups[0].albums, 2);
    EXPECT_EQ(artists.groups[0].tracks, 2);
    EXPECT_EQ(artists.groups[1].name, "Zed");
    EXPECT_EQ(artists.groups[1].tracks, 3);
    const auto composers = browseGroups(*store, LibraryGroupField::Composer, false, 0, 50);
    ASSERT_EQ(composers.groups.size(), 1u);
    EXPECT_EQ(composers.groups[0].name, "Bach");
    EXPECT_EQ(composers.groups[0].tracks, 2);
    const auto years = browseGroups(*store, LibraryGroupField::Year, false, 0, 50);
    ASSERT_EQ(years.groups.size(), 2u);
    EXPECT_EQ(years.groups[0].name, "2022"); // newest first
    EXPECT_EQ(years.groups[1].name, "2020");
    EXPECT_EQ(browseGroups(*store, LibraryGroupField::Genre, false, 1, 1).groups[0].name, "Rock");
}

TEST_F(LibraryViewsTest, InitialsMarkWhereEachLetterKanaAndHanBegin) {
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES
 (7,2,1,'c:\m\a\7.flac','audio',1,1,1),(8,2,1,'c:\m\a\8.flac','audio',1,1,1),(9,2,1,'c:\m\a\9.flac','audio',1,1,1);
INSERT INTO albums(id,folder_id,grouping_key,title,album_artist,year,added) VALUES
 (5,2,'e','1999','あいみょん',2001,50),(6,2,'f','delta','宇多田ヒカル',2002,60),(7,2,'g','あの夏','eve',2003,70);
INSERT INTO tracks(id,file_id,album_id,title,artist,album,year,disc_number,track_number,format,sample_rate,total_frames) VALUES
 (7,7,5,'x','あいみょん','1999',2001,1,1,'flac',1000,1000),(8,8,6,'y','宇多田ヒカル','delta',2002,1,1,'flac',1000,1000),
 (9,9,7,'z','eve','あの夏',2003,1,1,'flac',1000,1000);
)sql");
            for (int64_t track = 1; track <= 9; ++track) updateLibraryTrackText(db, track);
            for (int64_t album = 1; album <= 7; ++album) updateLibraryAlbumText(db, album);
        })
        .get();
    using Initials = std::vector<LibraryInitial>;
    const auto names = [&](LibraryGroupField field) {
        std::vector<std::string> out;
        for (const auto& group : browseGroups(*store, field, false, 0, 50).groups) out.push_back(group.name);
        return out;
    };
    EXPECT_EQ(names(LibraryGroupField::Artist), (std::vector<std::string>{"Amy", "eve", "Zed", "あいみょん", "宇多田ヒカル"}));
    EXPECT_EQ(groupInitials(*store, LibraryGroupField::Artist), (Initials{{"A", 0}, {"E", 1}, {"Z", 2}, {"あ", 3}, {"漢", 4}}));
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 50)),
              (std::vector<std::string>{"1999", "Alpha", "Beta", "delta", "あの夏"}));
    EXPECT_EQ(albumInitials(*store, AlbumSort::Title), (Initials{{"#", 0}, {"A", 1}, {"B", 2}, {"D", 3}, {"あ", 4}}));
    EXPECT_EQ(albumInitials(*store, AlbumSort::Title, {}, true), (Initials{{"あ", 0}, {"D", 1}, {"B", 2}, {"A", 3}, {"#", 4}}))
        << "reversed, the jump bar finds each initial where the reversed wall shows it";
    EXPECT_EQ(titles(browseAlbums(*store, AlbumSort::Artist, std::nullopt, 0, 50)),
              (std::vector<std::string>{"Alpha", "あの夏", "Beta", "1999", "delta"}));
    EXPECT_EQ(albumInitials(*store, AlbumSort::Artist), (Initials{{"A", 0}, {"E", 1}, {"Z", 2}, {"あ", 3}, {"漢", 4}}));
    EXPECT_EQ(albumInitials(*store, AlbumSort::Artist, {}, true), (Initials{{"漢", 0}, {"あ", 1}, {"Z", 2}, {"E", 3}, {"A", 4}}));
    EXPECT_TRUE(albumInitials(*store, AlbumSort::Year).empty());
    EXPECT_TRUE(groupInitials(*store, LibraryGroupField::Year).empty());
    EXPECT_EQ(libraryInitialLabels().size(), 29u);
}

TEST_F(LibraryViewsTest, TrackRowsSortByEachColumnInEitherDirection) {
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 50)), (std::vector<int64_t>{2, 3, 1, 4}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Title, true, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 1, 3, 2}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Album, false, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 2, 1, 3}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Artist, false, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 3, 2, 1}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Duration, true, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 1, 3, 2}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Year, true, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 2, 1, 3}));
    EXPECT_EQ(ids(browseTrackRows(*store, TrackSort::Added, true, std::nullopt, 0, 50)), (std::vector<int64_t>{4, 3, 2, 1}));
    const auto page = browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 1);
    EXPECT_EQ(page.total, 4);
    ASSERT_EQ(page.tracks.size(), 1u);
    EXPECT_EQ(page.tracks[0].durationMs, 10000);
    EXPECT_EQ(page.tracks[0].track, (LibraryTrackKey{2}));
    EXPECT_EQ(page.tracks[0].format, "flac");
}

// Go to playing finds a row where the listing shows it, in any order, and nowhere when the listing leaves it out.
TEST_F(LibraryViewsTest, APlayingRowIsFoundWhereItsListingShowsIt) {
    for (const auto sort :
         {TrackSort::Title, TrackSort::Artist, TrackSort::Album, TrackSort::Year, TrackSort::Duration, TrackSort::Added})
        for (const bool descending : {false, true}) {
            const auto rows = browseTrackRows(*store, sort, descending, std::nullopt, 0, 50).tracks;
            for (size_t i = 0; i < rows.size(); ++i)
                EXPECT_EQ(trackRowPosition(*store, sort, descending, std::nullopt, rows[i].track.file), int64_t(i));
        }
    for (const auto sort : {AlbumSort::Title, AlbumSort::Artist, AlbumSort::Year, AlbumSort::Added}) {
        const auto albums = browseAlbums(*store, sort, std::nullopt, 0, 10).albums;
        for (size_t i = 0; i < albums.size(); ++i)
            EXPECT_EQ(albumPosition(*store, sort, std::nullopt, false, albums[i].id), int64_t(i));
    }
    EXPECT_EQ(albumPosition(*store, AlbumSort::Title, std::nullopt, true, 1), std::nullopt);
    setAlbumFavorite(*store, {1}, true);
    EXPECT_EQ(albumPosition(*store, AlbumSort::Title, std::nullopt, true, 1), 0);
    EXPECT_EQ(trackRowPosition(*store, TrackSort::Title, false, std::nullopt, 999), std::nullopt);
}

// Playing albums takes their tracks album after album, each as its album lists them.
TEST_F(LibraryViewsTest, AlbumTrackPathsFollowTheAlbumsAndTheirTrackOrder) {
    std::vector<std::string> expected;
    for (const int64_t album : {2, 1})
        for (const auto& t : albumDetail(*store, album).tracks) expected.push_back(t.path);
    ASSERT_EQ(expected.size(), 4u);
    EXPECT_EQ(albumTrackPaths(*store, {2, 1}), expected);
    EXPECT_TRUE(albumTrackPaths(*store, {999}).empty());
}

TEST_F(LibraryViewsTest, FavoritesShowInTrackRowsAndAlbums) {
    const auto before = browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 50).revision;
    setTrackFavorite(*store, {{3}, {4}}, true);
    setTrackFavorite(*store, {{4}}, false);
    const auto rows = browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 50);
    EXPECT_NE(rows.revision, before);
    ASSERT_EQ(rows.tracks.size(), 4u);
    EXPECT_TRUE(rows.tracks[1].favorite);  // Song B
    EXPECT_FALSE(rows.tracks[3].favorite); // Song D, cleared again
    const auto detail = albumDetail(*store, 1);
    ASSERT_EQ(detail.tracks.size(), 3u);
    EXPECT_TRUE(detail.tracks[2].favorite);
    EXPECT_FALSE(detail.tracks[0].favorite);
    EXPECT_FALSE(detail.album.favorite);

    setAlbumFavorite(*store, {1}, true);
    EXPECT_TRUE(albumDetail(*store, 1).album.favorite);
    const auto wall = browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 10);
    ASSERT_EQ(wall.albums.size(), 2u);
    EXPECT_FALSE(wall.albums[0].favorite); // Alpha
    EXPECT_TRUE(wall.albums[1].favorite);  // Beta
    setAlbumFavorite(*store, {1}, false);
    EXPECT_FALSE(albumDetail(*store, 1).album.favorite);
    EXPECT_TRUE(albumDetail(*store, 1).tracks[2].favorite); // the album mark leaves track favorites alone
}

TEST_F(LibraryViewsTest, SmartListsFollowPlaysFavoritesAndTheDateAdded) {
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    store
        ->write([now](sqlite::Database& db) {
            db.exec("UPDATE files SET added=" + std::to_string(now - (int64_t{40} * 86400)) +
                    " WHERE id IN (1,2);"
                    "UPDATE files SET added=" +
                    std::to_string(now - 86400) +
                    " WHERE id=3;"
                    "UPDATE files SET added=" +
                    std::to_string(now) +
                    " WHERE id IN (4,5);"
                    "INSERT INTO stats(file_id,play_count,listened_ms) VALUES(1,3,1000),(2,3,2000),(5,9,9000);"
                    "INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES"
                    "(1,100,0,1000,1),(2,300,0,1000,1),(3,200,0,10,0),(5,400,0,1000,1);");
        })
        .get();
    const auto list = [&](SmartList smart) { return ids(smartTracks(*store, smart, 0, 50)); };
    EXPECT_EQ(list(SmartList::RecentlyAdded), (std::vector<int64_t>{4, 3})); // 5 is unavailable
    EXPECT_EQ(list(SmartList::MostPlayed), (std::vector<int64_t>{2, 1}));    // equal counts: more listening first
    EXPECT_EQ(list(SmartList::RecentlyPlayed), (std::vector<int64_t>{2, 3, 1}));
    EXPECT_EQ(list(SmartList::NeverPlayed), (std::vector<int64_t>{4, 3})); // 3 was heard but never counted
    store->write([](sqlite::Database& db) { db.exec("UPDATE stats SET play_count=4 WHERE file_id=1"); }).get();
    EXPECT_EQ(list(SmartList::MostPlayed), (std::vector<int64_t>{1, 2})); // plays are read again without a library change

    setTrackFavorite(*store, {{1}}, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    setTrackFavorite(*store, {{4}}, true);
    EXPECT_EQ(list(SmartList::Favorites), (std::vector<int64_t>{4, 1}));
    setTrackFavorite(*store, {{1}}, true); // keeps the time it became a favorite
    EXPECT_EQ(list(SmartList::Favorites), (std::vector<int64_t>{4, 1}));

    EXPECT_EQ(favoriteAlbums(*store, 0, 10).total, 0);
    setAlbumFavorite(*store, {1}, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    setAlbumFavorite(*store, {2}, true);
    const auto albums = favoriteAlbums(*store, 0, 10);
    ASSERT_EQ(albums.albums.size(), 2u);
    EXPECT_EQ(albums.albums[0].id, 2);
    EXPECT_EQ(albums.albums[1].id, 1);
    EXPECT_TRUE(albums.albums[0].favorite);
}

TEST_F(LibraryViewsTest, EachMonthListsTheTracksCountedInItByTheirPlays) {
    using namespace std::chrono;
    const auto seconds = [](year_month_day day) { return int64_t(sys_days{day}.time_since_epoch().count()) * 86400; };
    const int64_t now = seconds(2026y / December / 30);
    EXPECT_TRUE(playedMonths(*store, now).empty());
    const auto play = [&](int64_t file, int64_t localSeconds, int offsetMinutes, int64_t heardMs, bool counted) {
        store
            ->write([=](sqlite::Database& db) {
                db.exec("INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES(" + std::to_string(file) +
                        "," + std::to_string((localSeconds - int64_t{offsetMinutes} * 60) * 1000) + "," +
                        std::to_string(offsetMinutes) + "," + std::to_string(heardMs) + "," + (counted ? "1" : "0") + ")");
            })
            .get();
    };
    play(1, seconds(2026y / December / 1), 480, 1000, true);
    play(4, seconds(2026y / December / 31) + 86399, -720, 1000, true);
    play(4, seconds(2026y / December / 5), 480, 1000, true);
    play(2, seconds(2026y / December / 6), 480, 5000, true);
    play(3, seconds(2026y / December / 7), 480, 10, false);
    play(5, seconds(2026y / December / 7), 480, 1000, true);
    play(6, seconds(2026y / December / 7), 480, 1000, true);
    play(3, seconds(2026y / November / 7), 480, 10, false);
    play(1, seconds(2026y / October / 31) + 86399, 480, 1000, true);
    play(1, seconds(2026y / January / 1), 840, 1000, true);
    play(1, seconds(2025y / December / 31) + 86399, -720, 1000, true);
    store
        ->write([](sqlite::Database& db) {
            db.exec("INSERT INTO covers(id,source,file_id) VALUES(1,'folder',1),(2,'folder',4);"
                    "UPDATE albums SET cover_id=id WHERE id IN (1,2)");
        })
        .get();

    EXPECT_EQ(playedMonths(*store, now),
              (std::vector<PlayedMonth>{{"2026-12-01", 3, {1, 2}}, {"2026-10-01", 1, {1}}, {"2026-01-01", 1, {1}}}));
    const auto listed = [&](const std::string& month) { return ids(monthTracks(*store, month, 0, 50)); };
    EXPECT_EQ(listed("2026-12-01"), (std::vector<int64_t>{4, 2, 1}));
    EXPECT_EQ(listed("2026-10-01"), (std::vector<int64_t>{1}));
    EXPECT_TRUE(listed("2026-11-01").empty());
    const auto second = monthTracks(*store, "2026-12-01", 1, 1);
    EXPECT_EQ(second.total, 3);
    EXPECT_EQ(ids(second), (std::vector<int64_t>{2}));

    play(1, seconds(2026y / December / 30), 480, 1000, true);
    play(1, seconds(2026y / December / 30), 480, 1000, true);
    EXPECT_EQ(listed("2026-12-01"), (std::vector<int64_t>{1, 4, 2}));
    store->write([](sqlite::Database& db) { db.exec("DELETE FROM play_events WHERE id=(SELECT MAX(id) FROM play_events)"); })
        .get();
    play(2, seconds(2026y / December / 30) + 1, 480, 1000, true);
    EXPECT_EQ(listed("2026-12-01"), (std::vector<int64_t>{2, 1, 4}));
    EXPECT_EQ(playedMonths(*store, seconds(2027y / January / 1)).back().start, "2026-10-01");
}

TEST_F(LibraryViewsTest, FavoriteArtistsAndComposersAreKeptByName) {
    using Names = std::vector<std::pair<LibraryGroupField, std::string>>;
    const auto names = [](const LibraryGroupPage& page) {
        Names out;
        for (const auto& group : page.groups) out.emplace_back(group.field, group.name);
        return out;
    };
    const auto before = browseGroups(*store, LibraryGroupField::Artist, false, 0, 50).revision;
    setArtistFavorite(*store, {{LibraryGroupField::Artist, "Zed"}}, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    setArtistFavorite(*store, {{LibraryGroupField::Composer, "Bach"}, {LibraryGroupField::Artist, "Amy"}}, true);
    const auto artists = browseGroups(*store, LibraryGroupField::Artist, false, 0, 50);
    EXPECT_NE(artists.revision, before);
    ASSERT_EQ(artists.groups.size(), 2u);
    EXPECT_TRUE(artists.groups[0].favorite);
    EXPECT_TRUE(artists.groups[1].favorite);
    // Artists before composers, each the latest marked first.
    EXPECT_EQ(
        names(favoriteArtists(*store, 0, 50)),
        (Names{{LibraryGroupField::Artist, "Amy"}, {LibraryGroupField::Artist, "Zed"}, {LibraryGroupField::Composer, "Bach"}}));
    EXPECT_EQ(favoriteArtists(*store, 2, 1).total, 3);
    EXPECT_EQ(names(favoriteArtists(*store, 2, 1)), (Names{{LibraryGroupField::Composer, "Bach"}}));

    setArtistFavorite(*store, {{LibraryGroupField::Artist, "Amy"}}, false);
    setArtistFavorite(*store, {{LibraryGroupField::Artist, "Zed"}}, true); // keeps the time it became a favorite
    EXPECT_EQ(names(browseGroups(*store, LibraryGroupField::Artist, true, 0, 50)), (Names{{LibraryGroupField::Artist, "Zed"}}));
    EXPECT_FALSE(artistPage(*store, {LibraryGroupField::Artist, "Amy"}, 10, 50).favorite);
    EXPECT_TRUE(artistPage(*store, {LibraryGroupField::Composer, "Bach"}, 10, 50).favorite);
    // A composer mark is not an artist mark.
    setArtistFavorite(*store, {{LibraryGroupField::Composer, "Amy"}}, true);
    EXPECT_FALSE(artistPage(*store, {LibraryGroupField::Artist, "Amy"}, 10, 50).favorite);

    // A name that leaves the library is listed again when it returns.
    store->write([](sqlite::Database& db) { db.exec("UPDATE files SET available=0 WHERE id IN (1,2,3)"); }).get();
    EXPECT_EQ(names(favoriteArtists(*store, 0, 50)), (Names{}));
    store->write([](sqlite::Database& db) { db.exec("UPDATE files SET available=1 WHERE id IN (1,2,3)"); }).get();
    EXPECT_EQ(names(favoriteArtists(*store, 0, 50)),
              (Names{{LibraryGroupField::Artist, "Zed"}, {LibraryGroupField::Composer, "Bach"}}));
}

TEST_F(LibraryViewsTest, AlbumDetailListsEachFormatCombinationTheMostCommonFirst) {
    store
        ->write([](sqlite::Database& db) {
            db.exec("UPDATE tracks SET bits_per_sample=16,sample_rate=44100 WHERE id IN (1,2);"
                    "UPDATE tracks SET bits_per_sample=24,sample_rate=96000 WHERE id=3;");
        })
        .get();
    EXPECT_EQ(albumDetail(*store, 1).formats, (std::vector<LibraryAlbumFormat>{{"flac", 16, 44100, 2}, {"flac", 24, 96000, 1}}));
}

TEST_F(LibraryViewsTest, AFavoriteAlbumStaysAFavoriteWhenItsTracksMoveToAnotherAlbum) {
    setAlbumFavorite(*store, {2}, true);
    store->write([](sqlite::Database& db) { db.exec("UPDATE tracks SET album_id=1 WHERE id=4"); }).get();
    EXPECT_TRUE(albumDetail(*store, 1).album.favorite);
}

TEST_F(LibraryViewsTest, PagingRefusesAChangedRevision) {
    const auto first = browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 2);
    EXPECT_NO_THROW(browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 2, 2, first.revision));
    store->write([](sqlite::Database& db) { db.exec("UPDATE tracks SET title='Renamed' WHERE id=1"); }).get();
    EXPECT_THROW(browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 2, 2, first.revision), std::runtime_error);
    EXPECT_THROW(browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 2, first.revision), std::runtime_error);
    EXPECT_THROW(browseGroups(*store, LibraryGroupField::Artist, false, 0, 2, first.revision), std::runtime_error);
}

TEST_F(LibraryViewsTest, AlbumDetailListsTracksByDiscAndNumber) {
    const auto detail = albumDetail(*store, 1);
    EXPECT_EQ(detail.album.title, "Beta");
    ASSERT_EQ(detail.tracks.size(), 3u);
    EXPECT_EQ(detail.tracks[0].id, 2);
    EXPECT_EQ(detail.tracks[1].id, 1);
    EXPECT_EQ(detail.tracks[2].id, 3);
    EXPECT_EQ(detail.tracks[2].disc, 2);
    EXPECT_EQ(detail.formats, (std::vector<LibraryAlbumFormat>{{"flac", 0, 1000, 3}}));
    EXPECT_THROW(albumDetail(*store, 3), std::invalid_argument); // nothing available
    EXPECT_THROW(albumDetail(*store, 99), std::invalid_argument);
}

TEST_F(LibraryViewsTest, FoldersStartAtOnlineRootsAndListSubfoldersAndTracks) {
    // Folders without tracks below them are hidden: "empty" holds only a picture, "c" only a folder with nothing playable.
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO folders(id,root_id,parent_id,path) VALUES(5,1,1,'c:\m\empty'),(6,1,1,'c:\m\c'),(7,1,6,'c:\m\c\d');
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES(7,5,1,'c:\m\empty\cover.jpg','image',1,1,1);
)sql");
            spelledHere(db);
        })
        .get();
    const auto roots = browseFolder(*store, std::nullopt);
    ASSERT_EQ(roots.folders.size(), 1u); // the offline root is hidden
#if defined(_WIN32)
    EXPECT_EQ(roots.folders[0].path, "c:\\m");
    EXPECT_EQ(roots.folders[0].name, "m");
    const auto& location = roots.folders[0].location; // "COMPUTER › [C:] label › m"
    EXPECT_NE(location.find("[C:]"), std::string::npos);
    EXPECT_TRUE(location.ends_with("\xe2\x80\xba m"));
#else
    EXPECT_EQ(roots.folders[0].path, "/m");
    EXPECT_EQ(roots.folders[0].name, "m");
    EXPECT_EQ(roots.folders[0].location, "/m");
#endif
    EXPECT_TRUE(roots.tracks.empty());
    EXPECT_TRUE(roots.trail.empty());
    const auto top = browseFolder(*store, 1);
    ASSERT_EQ(top.folders.size(), 2u);
    EXPECT_EQ(top.folders[0].name, "a");
    EXPECT_EQ(top.folders[1].id, 3);
    store
        ->write([](sqlite::Database& db) {
            db.exec("INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) "
                    "VALUES(8,7,1,'c:\\m\\c\\d\\1.flac','audio',1,1,1);"
                    "INSERT INTO tracks(id,file_id,title) VALUES(7,8,'Nested');");
            spelledHere(db);
        })
        .get();
    EXPECT_EQ(browseFolder(*store, 1).folders.size(), 3u); // "c" has a track two levels down
    const auto a = browseFolder(*store, 2);
    EXPECT_TRUE(a.folders.empty());
    ASSERT_EQ(a.trail.size(), 2u);
    EXPECT_EQ(a.trail[0].name, "m");
    EXPECT_EQ(a.trail[1].id, 2);
    EXPECT_EQ(a.trail[1].name, "a");
    ASSERT_EQ(a.tracks.size(), 3u);
    EXPECT_EQ(a.tracks[0].id, 2);
    EXPECT_EQ(browseFolder(*store, 3).tracks.size(), 1u); // the unavailable file is not listed
    const auto all = libraryRoots(*store);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_TRUE(all[0].online);
    EXPECT_FALSE(all[1].online);
}

// The Folders page's trail starts with "Folders", the list of every library folder, at a library folder and two levels
// below it; its first item opens that list from either.
TEST_F(LibraryViewsTest, TheFolderTrailStartsWithTheListOfLibraryFolders) {
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO folders(id,root_id,parent_id,path,name) VALUES(6,1,1,'c:\m\c','c'),(7,1,6,'c:\m\c\d','d');
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES(8,7,1,'c:\m\c\d\1.flac','audio',1,1,1);
INSERT INTO tracks(id,file_id,title) VALUES(7,8,'Nested');
)sql");
            spelledHere(db);
        })
        .get();
    const auto atRoot = ui::folderTrail(browseFolder(*store, 1).trail, "Folders");
    EXPECT_EQ(atRoot, (std::vector<ui::FolderStep>{{std::nullopt, "Folders"}, {1, "m"}}));
    const auto below = ui::folderTrail(browseFolder(*store, 7).trail, "Folders");
    EXPECT_EQ(below, (std::vector<ui::FolderStep>{{std::nullopt, "Folders"}, {1, "m"}, {6, "c"}, {7, "d"}}));
    for (const auto& trail : {atRoot, below}) {
        const auto opened = browseFolder(*store, trail.front().folder);
        ASSERT_EQ(opened.folders.size(), 1u); // the online library folder; the offline one is hidden
        EXPECT_EQ(opened.folders[0].id, 1);
        EXPECT_TRUE(opened.trail.empty());
    }
}

TEST_F(LibraryViewsTest, AWholeDriveListsAndPlaysWhatIsBelowIt) {
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO roots(id,path,added,online) VALUES(3,'e:\',0,1);
INSERT INTO folders(id,root_id,parent_id,path) VALUES(8,3,NULL,'e:\'),(9,3,8,'e:\x');
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES
 (8,9,3,'e:\x\1.flac','audio',1,1,1),(9,8,3,'e:\top.flac','audio',1,1,1);
INSERT INTO tracks(id,file_id,title) VALUES(8,8,'Nested'),(9,9,'Top');
)sql");
            spelledHere(db);
        })
        .get();
    const auto drive = browseFolder(*store, 8);
    ASSERT_EQ(drive.folders.size(), 1u);
    EXPECT_EQ(drive.folders[0].id, 9);
    ASSERT_EQ(drive.tracks.size(), 1u);
    EXPECT_EQ(drive.tracks[0].id, 9);
    std::vector<int64_t> order;
    for (const auto& t : folderTracks(*store, 8)) order.push_back(t.id);
    EXPECT_EQ(order, (std::vector<int64_t>{8, 9}));
}

TEST_F(LibraryViewsTest, FoldersCountTheTracksBelowThemAndPlayInTreeOrder) {
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES(7,1,1,'c:\m\loose.flac','audio',1,1,1);
INSERT INTO tracks(id,file_id,title) VALUES(7,7,'Loose');
)sql");
            spelledHere(db);
        })
        .get();
    const auto roots = browseFolder(*store, std::nullopt);
    ASSERT_EQ(roots.folders.size(), 1u);
    EXPECT_EQ(roots.folders[0].tracks, 5); // three in "a", the available one in "b" and its own
    const auto top = browseFolder(*store, 1);
    ASSERT_EQ(top.folders.size(), 2u);
    EXPECT_EQ(top.folders[0].tracks, 3);
    EXPECT_EQ(top.folders[1].tracks, 1);
    // Each subfolder in disc and track order, then the folder's own tracks.
    std::vector<int64_t> order;
    for (const auto& t : folderTracks(*store, 1)) order.push_back(t.id);
    EXPECT_EQ(order, (std::vector<int64_t>{2, 1, 3, 4, 7}));
    EXPECT_TRUE(folderTracks(*store, 4).empty()); // an offline root
}

TEST_F(LibraryViewsTest, AFolderTrackPlaysOnToTheEndOfItsLibraryFolder) {
    store
        ->write([](sqlite::Database& db) {
            db.exec(R"sql(
INSERT INTO folders(id,root_id,parent_id,path) VALUES(6,1,1,'c:\m\c'),(7,1,6,'c:\m\c\d');
INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime,available) VALUES
 (7,1,1,'c:\m\loose.flac','audio',1,1,1),(8,7,1,'c:\m\c\d\1.flac','audio',1,1,1),(9,6,1,'c:\m\c\1.flac','audio',1,1,1);
INSERT INTO tracks(id,file_id,title) VALUES(7,7,'Loose'),(8,8,'Nested'),(9,9,'Own');
)sql");
            spelledHere(db);
        })
        .get();
    const auto from = [&](int64_t track) {
        std::vector<int64_t> order;
        for (const auto& t : folderTracksFrom(*store, track)) order.push_back(t.id);
        return order;
    };
    // Through the folders after it, each subfolder's tracks before a folder's own, up to the library folder's own.
    EXPECT_EQ(from(1), (std::vector<int64_t>{1, 3, 4, 8, 9, 7}));
    EXPECT_EQ(from(2), (std::vector<int64_t>{2, 1, 3, 4, 8, 9, 7}));
    EXPECT_EQ(from(8), (std::vector<int64_t>{8, 9, 7}));
    EXPECT_EQ(from(7), (std::vector<int64_t>{7}));
    EXPECT_TRUE(from(5).empty()); // an unavailable file
    EXPECT_TRUE(from(6).empty()); // an offline library folder
    EXPECT_TRUE(from(99).empty());
    // A file's folders, as the Folders page marks them while it plays.
    EXPECT_EQ(fileFolders(*store, 8), (std::vector<int64_t>{1, 6, 7}));
    EXPECT_EQ(fileFolders(*store, 9), (std::vector<int64_t>{1, 6}));
    EXPECT_EQ(fileFolders(*store, 7), (std::vector<int64_t>{1}));
    EXPECT_TRUE(fileFolders(*store, 99).empty());
    // A folder played plays on the same way: its tracks lead what follows from its first track.
    for (const int64_t folder : {1, 2, 6, 7}) {
        std::vector<int64_t> own;
        for (const auto& t : folderTracks(*store, folder)) own.push_back(t.id);
        ASSERT_FALSE(own.empty()) << folder;
        const auto on = from(own.front());
        ASSERT_GE(on.size(), own.size()) << folder;
        EXPECT_TRUE(std::equal(own.begin(), own.end(), on.begin())) << folder;
    }
}

TEST_F(LibraryViewsTest, DeepPagesOfAHundredThousandTracksStayFast) {
    store
        ->write([](sqlite::Database& db) {
            db.exec("INSERT INTO folders(id,root_id,parent_id,path) VALUES(10,1,1,'c:\\m\\big');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "SELECT 1000+x,10,1,printf('c:\\m\\big\\%06d.flac',x),'audio',1,1 FROM n;"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<1000) "
                    "INSERT INTO albums(id,folder_id,grouping_key,title,album_artist,added,sort_key) "
                    "SELECT 100+x,10,'big'||x,printf('Album %04d',x),'Artist',x,CAST(printf('album %04d',x) AS BLOB) FROM n;"
                    "INSERT INTO "
                    "tracks(file_id,album_id,title,artist,album,sample_rate,total_frames,title_sort,artist_sort,album_sort) "
                    "SELECT id,101+(id-1001)%1000,printf('Track %06d',id),'Artist','Album',1000,1000,"
                    "CAST(printf('track %06d',id) AS BLOB),CAST('artist' AS BLOB),CAST('album' AS BLOB) FROM files WHERE "
                    "folder_id=10;");
        })
        .get();
    // The first page of a listing builds its order once per library revision; later pages only read their slice.
    const auto coldStart = std::chrono::steady_clock::now();
    ASSERT_EQ(browseTrackRows(*store, TrackSort::Title, false, std::nullopt, 0, 100).total, 100004);
    const double trackCold = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - coldStart).count();
    const auto albumStart = std::chrono::steady_clock::now();
    ASSERT_EQ(browseAlbums(*store, AlbumSort::Title, std::nullopt, 0, 100).total, 1002);
    const double albumCold = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - albumStart).count();
    std::mt19937 random(std::random_device{}());
    std::vector<double> tracks, albums, trackCpu, albumCpu;
    for (int i = 0; i < 30; ++i) {
        auto start = std::chrono::steady_clock::now();
        auto cpuStart = camel::platform::threadCpuMilliseconds();
        const auto page = browseTrackRows(*store, TrackSort::Title, false, std::nullopt, int64_t(random() % 99'900), 100);
        trackCpu.push_back(camel::platform::threadCpuMilliseconds() - cpuStart);
        tracks.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        ASSERT_EQ(page.tracks.size(), 100u);
        start = std::chrono::steady_clock::now();
        cpuStart = camel::platform::threadCpuMilliseconds();
        const auto wall = browseAlbums(*store, AlbumSort::Title, std::nullopt, int64_t(random() % 900), 100);
        albumCpu.push_back(camel::platform::threadCpuMilliseconds() - cpuStart);
        albums.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        ASSERT_EQ(wall.albums.size(), 100u);
    }
    for (auto* times : {&tracks, &albums, &trackCpu, &albumCpu}) std::sort(times->begin(), times->end());
    const double trackP95 = tracks[28], albumP95 = albums[28], trackCpuP95 = trackCpu[28], albumCpuP95 = albumCpu[28];
    RecordProperty("track_order_cold_ms", std::to_string(trackCold));
    RecordProperty("album_order_cold_ms", std::to_string(albumCold));
    RecordProperty("track_page_p95_ms", std::to_string(trackP95));
    RecordProperty("album_page_p95_ms", std::to_string(albumP95));
    std::cout << "100k orders cold " << trackCold << " / " << albumCold << " ms; random page p95 tracks " << trackP95
              << " ms, albums " << albumP95 << " ms, on the processor " << trackCpuP95 << " / " << albumCpuP95 << " ms" << '\n'
              << std::flush;
#ifdef NDEBUG
    EXPECT_LT(trackCpuP95, 50.0);
    EXPECT_LT(albumCpuP95, 100.0);
    EXPECT_LT(trackCold, 3000.0);
    EXPECT_LT(albumCold, 3000.0);
#endif
}

} // namespace

// A folder opened, closed and opened again while the library is busy has two reads on their way: only the last lists
// its rows, or they would be listed twice.
TEST(TreeReads, OnlyAFoldersLastReadListsItsRows) {
    ui::TreeReads reads;
    const auto first = reads.start(7);
    const auto second = reads.start(7);
    const auto other = reads.start(8);
    EXPECT_FALSE(reads.current(7, first));
    EXPECT_TRUE(reads.current(7, second));
    EXPECT_TRUE(reads.current(8, other));
}

TEST(FolderTree, OpenFoldersAreReadBelowTheirOwnRows) {
    std::map<int64_t, LibraryFolderListing> listings;
    const auto folder = [](int64_t id) {
        LibraryFolderEntry entry;
        entry.id = id;
        return entry;
    };
    const auto track = [](int64_t id) {
        LibraryTrackRow row;
        row.id = id;
        return row;
    };
    listings[0].folders = {folder(1), folder(2)};
    listings[1].folders = {folder(3), folder(4)};
    listings[1].tracks = {track(11)};
    listings[2].tracks = {track(21)};
    listings[4].tracks = {track(41), track(42)};
    std::vector<int64_t> asked;
    ui::TreeLines tree;
    ui::readTree(tree, std::nullopt, 0, {1, 4, 9}, [&](std::optional<int64_t> id) {
        asked.push_back(id.value_or(0));
        return listings[id.value_or(0)];
    });
    using Line = std::tuple<int64_t, int, bool>;
    std::vector<Line> lines;
    lines.reserve(tree.lines.size());
    for (const auto& line : tree.lines)
        lines.emplace_back(std::visit([](const auto& entry) { return entry.id; }, line.entry), line.depth, line.open);
    EXPECT_EQ(lines,
              (std::vector<Line>{
                  {1, 0, true}, {3, 1, false}, {4, 1, true}, {41, 2, false}, {42, 2, false}, {11, 1, false}, {2, 0, false}}));
    EXPECT_EQ(asked, (std::vector<int64_t>{0, 1, 4}));
    ASSERT_EQ(tree.tracks.size(), 2u);
    EXPECT_EQ(tree.tracks[4].size(), 2u);
    EXPECT_EQ(tree.tracks[1].size(), 1u);
}

TEST(FolderTree, AFolderOpenedIsReadFromItsOwnDepth) {
    ui::TreeLines tree;
    ui::readTree(tree, 7, 3, {7, 8}, [](std::optional<int64_t> id) {
        LibraryFolderListing listing;
        if (id == 7) listing.folders.emplace_back().id = 8;
        return listing;
    });
    ASSERT_EQ(tree.lines.size(), 1u);
    EXPECT_EQ(tree.lines[0].depth, 3);
    EXPECT_TRUE(tree.lines[0].open);
}
