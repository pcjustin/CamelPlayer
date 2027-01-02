// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include "Server/Library/LibraryViews.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

#include "Common/platform/Threads.h"
#include "TestUtil.h"

using namespace camel::server;

namespace {

struct Song {
    int64_t id;
    std::string artist, composer, genre;
    int64_t year = 0;
    int64_t album = 0;
};

class AutoplayTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto directory =
            testutil::tempDir() / (std::string("autoplay-") + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::filesystem::remove_all(directory);
        store = std::make_unique<LibraryStore>(directory);
        run("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
            "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music');");
    }

    void run(const std::string& sql) {
        store->write([&](sqlite::Database& db) { db.exec(sql); }).get();
    }

    void add(const std::vector<Song>& songs) {
        store
            ->write([&](sqlite::Database& db) {
                for (const auto& song : songs) {
                    if (song.album)
                        db.prepare("INSERT OR IGNORE INTO albums(id,folder_id,grouping_key,title,added) VALUES(?1,1,?1,?1,0)")
                            .bind(1, song.album)
                            .run();
                    db.prepare("INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) VALUES(?1,1,1,?2,'audio',1,1)")
                        .bind(1, song.id)
                        .bind(2, path(song.id))
                        .run();
                    db.prepare("INSERT INTO tracks(id,file_id,title,year,album_id) VALUES(?1,?1,?1,nullif(?2,0),nullif(?3,0))")
                        .bind(1, song.id)
                        .bind(2, song.year)
                        .bind(3, song.album)
                        .run();
                    for (const auto& [field, value] :
                         {std::pair{"artist", song.artist}, {"composer", song.composer}, {"genre", song.genre}}) {
                        if (value.empty()) continue;
                        db.prepare("INSERT INTO track_values(track_id,field,position,value,value_norm) "
                                   "VALUES(?1,?2,0,?3,lower(?3))")
                            .bind(1, song.id)
                            .bind(2, std::string_view(field))
                            .bind(3, value)
                            .run();
                    }
                }
            })
            .get();
    }

    static std::string path(int64_t id) { return "C:/music/" + std::to_string(id) + ".flac"; }

    std::map<int64_t, double> fitting(const AutoplayQueue& queue) const {
        auto db = store->openReader();
        std::map<int64_t, double> weights;
        for (const auto& track : fittingTracks(db, queue)) weights[track.file] = track.weight;
        return weights;
    }

    std::set<int64_t> files(const AutoplayQueue& queue) const {
        std::set<int64_t> ids;
        for (const auto& [file, weight] : fitting(queue)) ids.insert(file);
        return ids;
    }

    std::set<std::string> picks(const AutoplayQueue& queue, bool similar) const {
        auto db = store->openReader();
        std::set<std::string> paths;
        for (int i = 0; i < 100; ++i) paths.insert(autoplayTrack(db, queue, similar).value_or(""));
        return paths;
    }

    std::unique_ptr<LibraryStore> store;
};

} // namespace

TEST_F(AutoplayTest, TracksOfTheGenrePlayedFitAndOthersDoNot) {
    add({{.id = 1, .artist = "Ann", .genre = "Jazz"},
         {.id = 2, .artist = "Bob", .genre = "jazz"},
         {.id = 3, .artist = "Cat", .genre = "Rock"},
         {.id = 4, .artist = "Dan"}});
    EXPECT_EQ(files({.played = {1}, .queued = {1}}), (std::set<int64_t>{2}));
}

TEST_F(AutoplayTest, ArtistsWhoShareATrackAnAlbumOrAComposerFit) {
    add({{.id = 1, .artist = "Ann", .composer = "Zoe", .album = 1},
         {.id = 2, .artist = "Bob", .album = 1},
         {.id = 3, .artist = "Bob", .album = 2},
         {.id = 4, .artist = "Cat", .composer = "Zoe", .album = 3},
         {.id = 5, .artist = "Ann", .album = 4},
         {.id = 6, .artist = "Dan", .album = 5}});
    const auto weights = fitting({.played = {1}, .queued = {1}});
    ASSERT_EQ(weights.size(), 4u);
    EXPECT_FALSE(weights.contains(6));
    EXPECT_GT(weights.at(5), weights.at(3)) << "the artist played comes before one beside them";
}

TEST_F(AutoplayTest, NearerYearsFavoritesAndPlaysWeighMore) {
    add({{.id = 1, .artist = "Ann", .genre = "Jazz", .year = 1990},
         {.id = 2, .artist = "B2", .genre = "Jazz", .year = 1991},
         {.id = 3, .artist = "B3", .genre = "Jazz", .year = 2020},
         {.id = 4, .artist = "B4", .genre = "Jazz", .year = 1991},
         {.id = 5, .artist = "B5", .genre = "Jazz", .year = 1991},
         {.id = 6, .artist = "B6", .genre = "Jazz", .year = 1991},
         {.id = 7, .artist = "B7", .genre = "Jazz", .year = 1991, .album = 1},
         {.id = 8, .artist = "B8", .genre = "Jazz"}});
    run("INSERT INTO stats(file_id,favorite) VALUES(4,1);INSERT INTO stats(file_id,play_count) VALUES(5,8);"
        "INSERT INTO favorite_names(field,name,added) VALUES('artist','B6',0);"
        "INSERT INTO stats(file_id,album_favorite) VALUES(7,1);");
    const auto weights = fitting({.played = {1}, .queued = {1}});
    ASSERT_EQ(weights.size(), 7u);
    EXPECT_GT(weights.at(2), weights.at(3));
    EXPECT_GT(weights.at(2), weights.at(8));
    for (const int64_t liked : {4, 5, 6, 7}) EXPECT_GT(weights.at(liked), weights.at(2)) << liked;
}

TEST_F(AutoplayTest, WhatIsQueuedPlayedThisWeekOrByAnArtistJustHeardWaits) {
    add({{.id = 1, .artist = "Ann", .genre = "Jazz"},
         {.id = 2, .artist = "Ann", .genre = "Jazz"},
         {.id = 3, .artist = "Bob", .genre = "Jazz"},
         {.id = 4, .artist = "Cat", .genre = "Jazz"},
         {.id = 5, .artist = "Dan", .genre = "Jazz"}});
    run("INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES(4,5000,0,1,1),(5,100,0,1,1);");
    EXPECT_EQ(files({.played = {1}, .queued = {1, 3}, .recent = {1}, .since = 1000}), (std::set<int64_t>{5}));
}

TEST_F(AutoplayTest, NothingFittingGoesOnAtRandomAndRandomTakesAnyTrack) {
    add({{.id = 1, .artist = "Ann", .genre = "Jazz"},
         {.id = 2, .artist = "Bob", .genre = "Jazz"},
         {.id = 3, .artist = "Cat", .genre = "Rock"},
         {.id = 4, .artist = "Dan"}});
    EXPECT_EQ(picks({.played = {1}, .queued = {1}}, true), (std::set<std::string>{path(2)}));
    EXPECT_EQ(picks({.played = {1}, .queued = {1}}, false), (std::set<std::string>{path(2), path(3), path(4)}));
    EXPECT_EQ(picks({.played = {4}, .queued = {4}}, true), (std::set<std::string>{path(1), path(2), path(3)}));
    EXPECT_EQ(picks({}, true), (std::set<std::string>{path(1), path(2), path(3), path(4)}));
}

TEST_F(AutoplayTest, WhenEveryTrackWasPlayedThisWeekTheOneLongestAgoFollows) {
    add({{.id = 1, .genre = "Jazz"}, {.id = 2, .genre = "Jazz"}, {.id = 3, .genre = "Rock"}});
    run("INSERT INTO play_events(file_id,started,utc_offset,heard_ms,counted) VALUES(2,5000,0,1,1),(3,4000,0,1,1);");
    const AutoplayQueue queue{.played = {1}, .queued = {1}, .since = 1000};
    EXPECT_EQ(picks(queue, true), (std::set<std::string>{path(3)}));
    EXPECT_EQ(picks({.queued = {1, 2, 3}}, true), (std::set<std::string>{""}));
}

TEST_F(AutoplayTest, AHiddenCopyAndAnOfflineFileAreNeverPicked) {
    add({{.id = 1, .genre = "Jazz"}, {.id = 2, .genre = "Jazz"}, {.id = 3, .genre = "Jazz"}, {.id = 4, .genre = "Jazz"}});
    run("INSERT INTO hidden_duplicates(path,kept) VALUES('C:/music/3.flac','C:/music/1.flac');"
        "UPDATE files SET available=0 WHERE id=4;");
    for (const bool similar : {true, false})
        EXPECT_EQ(picks({.played = {1}, .queued = {1}}, similar), (std::set<std::string>{path(2)})) << similar;
}

TEST_F(AutoplayTest, PicksInALibraryOfOneHundredThousandTracksWithinAQuarterSecond) {
    run("WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000) "
        "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) SELECT x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
        "INSERT INTO albums(id,folder_id,grouping_key,title,added) SELECT id,1,id,id,0 FROM files WHERE id<=10000;"
        "INSERT INTO tracks(id,file_id,title,year,album_id) SELECT id,id,id,1970+id%50,1+id/10 FROM files WHERE id<100000;"
        "INSERT INTO track_values(track_id,field,position,value,value_norm) "
        "SELECT id,'artist',0,'Artist '||(id/50),'artist '||(id/50) FROM tracks;"
        "INSERT INTO track_values(track_id,field,position,value,value_norm) SELECT id,'genre',0,'Pop','pop' FROM tracks;"
        "INSERT INTO stats(file_id,play_count,favorite) SELECT id,id%7,id%11=0 FROM tracks WHERE id%3=0;"
        "ANALYZE;");
    auto db = store->openReader();
    std::vector<int64_t> queued;
    for (int64_t id = 5; id <= 500; id += 5) queued.push_back(id);
    const AutoplayQueue queue{.played = {5, 10, 15}, .queued = queued, .recent = {490, 495, 500}};
    ASSERT_GT(fittingTracks(db, queue).size(), 1900u);
    const auto processorTimeOfAPick = [&] {
        const double start = camel::platform::threadCpuMilliseconds();
        EXPECT_TRUE(autoplayTrack(db, queue, true).has_value());
        return camel::platform::threadCpuMilliseconds() - start;
    };
    constexpr double kTargetMs = 250.0 * testutil::kSlowdown;
    double ms = processorTimeOfAPick();
    for (int again = 0; again < 2 && ms >= kTargetMs; ++again) ms = std::min(ms, processorTimeOfAPick());
    std::printf("autoplay pick from 100,000 tracks of one genre: %.0f ms\n", ms);
    EXPECT_LT(ms, kTargetMs);
}
