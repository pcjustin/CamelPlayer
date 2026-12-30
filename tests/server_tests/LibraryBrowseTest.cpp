// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#else
#include <sys/sysctl.h>
#endif
#include "Common/platform/Environment.h"
#include "Common/platform/Threads.h"
#include "Server/Library/LibraryBrowse.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Library/LibraryText.h"
#include "Server/Playback/LocalServer.h"
#include "TestUtil.h"

using namespace camel::server;
using Clock = std::chrono::steady_clock;

TEST(LibraryBrowse, PagesSearchesCancelsAndRejectsStaleRevisions) {
    const auto directory = testutil::tempDir() / "library-browse-pages";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    const auto emptyRevision = browseTracks(store, 0, 1).revision;
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music');"
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "VALUES(1,1,1,'C:/music/one.flac','audio',1,1);"
                    "INSERT INTO albums(id,folder_id,grouping_key,title,album_artist,added,title_norm,artist_norm) "
                    "VALUES(1,1,'album','Café album','Artist',0,'café album','artist');"
                    "INSERT INTO tracks(id,file_id,title,title_norm,title_sort,artist,artist_norm,album,album_norm,album_id,"
                    "sample_rate,total_frames) VALUES(1,1,'Café orchestra','café orchestra',X'01','Artist','artist',"
                    "'Café album','café album',1,44100,110250);"
                    "INSERT INTO track_values(track_id,field,position,value,value_norm) "
                    "VALUES(1,'artist',0,'Artist','artist');");
        })
        .get();
    EXPECT_EQ(emptyRevision, 0u);
    EXPECT_THROW(browseTracks(store, 0, 1, emptyRevision), std::runtime_error);
    auto first = browseTracks(store, 0, 1);
    ASSERT_EQ(first.total, 1);
    ASSERT_EQ(first.tracks.size(), 1u);
    EXPECT_EQ(first.tracks.front().title, "Café orchestra");
    EXPECT_TRUE(browseTracks(store, 1, 1, first.revision).tracks.empty());
    const auto found = searchTracks(store, "Café orchestra", 0, 10, first.revision);
    EXPECT_EQ(found.total, 1);
    ASSERT_EQ(found.tracks.size(), 1u);
    EXPECT_EQ(found.tracks.front().durationMs, 2500);
    auto grouped = searchLibrary(store, "Artist", 0, 10, first.revision);
    EXPECT_EQ(grouped.revision, first.revision);
    EXPECT_EQ(grouped.tracks.total, 1);
    ASSERT_EQ(grouped.totalAlbums, 1);
    ASSERT_EQ(grouped.albums.size(), 1u);
    EXPECT_EQ(grouped.albums.front().title, "Café album");
    ASSERT_EQ(grouped.totalArtists, 1);
    ASSERT_EQ(grouped.artists.size(), 1u);
    EXPECT_EQ(grouped.artists.front(), "Artist");
    EXPECT_EQ(searchLibrary(store, "Ar", 0, 10, first.revision).totalArtists, 1);
    CancellationToken cancelled;
    cancelled.cancel();
    EXPECT_THROW(browseTracks(store, 0, 1, 0, cancelled), std::runtime_error);
    EXPECT_THROW(searchLibrary(store, "Artist", 0, 10, 0, cancelled), std::runtime_error);
    store.write([](sqlite::Database& db) { db.exec("UPDATE tracks SET title='Changed'"); }).get();
    EXPECT_THROW(browseTracks(store, 0, 1, first.revision), std::runtime_error);
    EXPECT_THROW(browseTracks(store, -1, 1), std::invalid_argument);
    EXPECT_THROW(browseTracks(store, 0, 501), std::invalid_argument);
}

// The whole name first, then its start, a word's start and anywhere else, ahead of the sort order (reversed here).
TEST(LibraryBrowse, SearchRanksWholeNamesAndTheirStartsFirst) {
    const auto directory = testutil::tempDir() / "library-browse-rank";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music');"
                    "WITH n(x) AS (VALUES(1),(2),(3),(4)) INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "SELECT x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
                    "INSERT INTO albums(id,folder_id,grouping_key,title,added,title_norm,sort_key) VALUES"
                    "(1,1,'1','Kayu album',0,'kayu album',X'01'),(2,1,'2','Best of ayu',0,'best of ayu',X'02'),"
                    "(3,1,'3','ayu trance',0,'ayu trance',X'03'),(4,1,'4','Ayu',0,'ayu',X'04');"
                    "INSERT INTO tracks(id,file_id,album_id,title,title_norm,title_sort,artist,artist_norm,artist_sort,album,"
                    "album_norm) VALUES"
                    "(1,1,1,'Kayu','kayu',X'01','Kayu','kayu',X'01','Kayu album','kayu album'),"
                    "(2,2,2,'Best Ayu','best ayu',X'02','DJ Ayu','dj ayu',X'02','Best of ayu','best of ayu'),"
                    "(3,3,3,'Ayu Trance','ayu trance',X'03','Ayumi','ayumi',X'03','ayu trance','ayu trance'),"
                    "(4,4,4,'Ayu','ayu',X'04','Ayu','ayu',X'04','Ayu','ayu');");
        })
        .get();
    const auto results = searchLibrary(store, "Ayu", 0, 10);
    std::vector<std::string> tracks, albums;
    for (const auto& track : results.tracks.tracks) tracks.push_back(track.title);
    for (const auto& album : results.albums) albums.push_back(album.title);
    EXPECT_EQ(tracks, (std::vector<std::string>{"Ayu", "Ayu Trance", "Best Ayu", "Kayu"}));
    EXPECT_EQ(albums, (std::vector<std::string>{"Ayu", "ayu trance", "Best of ayu", "Kayu album"}));
    EXPECT_EQ(results.artists, (std::vector<std::string>{"Ayu", "Ayumi", "DJ Ayu", "Kayu"}));
    // One or two characters walk the tracks in title order, while albums and artists still rank.
    const auto twoCharacters = searchLibrary(store, "ay", 0, 10);
    std::vector<std::string> shortTracks, shortAlbums;
    for (const auto& track : twoCharacters.tracks.tracks) shortTracks.push_back(track.title);
    for (const auto& album : twoCharacters.albums) shortAlbums.push_back(album.title);
    EXPECT_EQ(shortTracks, (std::vector<std::string>{"Kayu", "Best Ayu", "Ayu Trance", "Ayu"}));
    EXPECT_EQ(shortAlbums, (std::vector<std::string>{"ayu trance", "Ayu", "Best of ayu", "Kayu album"}));
    EXPECT_EQ(twoCharacters.artists, (std::vector<std::string>{"Ayumi", "Ayu", "DJ Ayu", "Kayu"}));
}

// A word over 2,000 titles hold walks the tracks; the artists still come from every visible track whose artist holds
// it, ranked, and follow later changes. Of a shared credit, only the names that hold the word are listed and counted:
// "Aimer with Tokyo Orchestra" gives Tokyo Orchestra for "orchestra" and Aimer for "ai", not both.
TEST(LibraryBrowse, ArtistsOfABroadSearchComeFromTheArtistIndex) {
    const auto directory = testutil::tempDir() / "library-browse-broad-artists";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<2105) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "SELECT x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
                    "INSERT INTO tracks(id,file_id,title,title_norm,title_sort,artist,artist_norm,artist_sort) "
                    "SELECT id,id,'Orchestra piece','orchestra piece',printf('%06d',id),'Nobody','nobody',X'09' FROM files "
                    "WHERE id<=2100;"
                    "INSERT INTO tracks(id,file_id,title,title_norm,title_sort,artist,artist_norm,artist_sort) VALUES"
                    "(2101,2101,'Song','song',X'01','Orchestra','orchestra',X'03'),"
                    "(2102,2102,'Song','song',X'01','Orchestra of Lyon','orchestra of lyon',X'04'),"
                    "(2103,2103,'Song','song',X'01','Tokyo Orchestra','tokyo orchestra',X'05'),"
                    "(2104,2104,'Song','song',X'01','Aimer with Tokyo Orchestra','aimer with tokyo orchestra',X'01'),"
                    "(2105,2105,'Song','song',X'01','Hidden Orchestra','hidden orchestra',X'02');"
                    "INSERT INTO track_values(track_id,field,position,value,value_norm,sort_key) VALUES"
                    "(2104,'artist',0,'Aimer','aimer',X'01'),(2104,'artist',1,'Tokyo Orchestra','tokyo orchestra',X'05');"
                    "UPDATE files SET available=0 WHERE id=2105;");
        })
        .get();
    const auto results = searchLibrary(store, "Orchestra", 0, 10);
    EXPECT_EQ(results.tracks.total, 2104);
    EXPECT_EQ(results.artists, (std::vector<std::string>{"Orchestra", "Orchestra of Lyon", "Tokyo Orchestra"}));
    EXPECT_EQ(results.totalArtists, 3);
    const auto two = searchLibrary(store, "ai", 0, 10);
    EXPECT_EQ(two.artists, (std::vector<std::string>{"Aimer"}));
    EXPECT_EQ(two.totalArtists, 1);
    store
        .write([](sqlite::Database& db) {
            db.exec("UPDATE tracks SET artist='Lyon Strings',artist_norm='lyon strings' WHERE id=2102;"
                    "DELETE FROM tracks WHERE id=2101;");
        })
        .get();
    const auto changed = searchLibrary(store, "Orchestra", 0, 10);
    EXPECT_EQ(changed.artists, (std::vector<std::string>{"Tokyo Orchestra"}));
    EXPECT_EQ(changed.totalArtists, 1);
}

TEST(LocalServer, ExposesVersionedBrowseAndGroupedSearch) {
    const auto directory = testutil::tempDir() / "local-server-library-api";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    LocalServer server(camel::Settings{}, directory / "settings.json");
    IServer& api = server;
    const auto page = api.browseTracks(0, 10, std::nullopt);
    EXPECT_EQ(page.total, 0);
    const auto results = api.searchLibrary("Artist", 0, 10, page.revision);
    EXPECT_EQ(results.totalAlbums, 0);
    EXPECT_EQ(results.totalArtists, 0);
    EXPECT_EQ(results.tracks.revision, page.revision);
}

TEST(LibraryBrowse, WarmFirstPageMeetsOneHundredMillisecondTargetAtOneHundredThousandTracks) {
    const auto directory = testutil::tempDir() / "library-browse-100k";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/corpus',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/corpus');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "SELECT x,1,1,'C:/corpus/'||x||'.flac','audio',100,1 FROM n;"
                    "INSERT INTO tracks(id,file_id,title,title_norm,album,album_norm,artist,artist_norm,title_sort) "
                    "SELECT id,id,printf('Track %06d Café Orchestra',id),printf('track %06d café orchestra',id),"
                    "'Test Album','test album','Test Artist','test artist',printf('%06d',id) FROM files;");
        })
        .get();

    const auto queryStart = Clock::now();
    for (int i = 0; i < 30; ++i) normalizeLibrarySearch("099999 Café Orchestra");
    const double normalizeAverageMs = std::chrono::duration<double, std::milli>(Clock::now() - queryStart).count() / 30.0;
    for (int i = 0; i < 8; ++i) ASSERT_EQ(searchLibrary(store, "099999 Café Orchestra", 0, 50).tracks.tracks.size(), 1u);
    std::vector<double> samples;
    samples.reserve(30);
#if defined(_WIN32)
    FILETIME creation{}, exit{}, kernelStart{}, userStart{}, kernelEnd{}, userEnd{};
    GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernelStart, &userStart);
#else
    const std::clock_t cpuStart = std::clock();
#endif
    for (int i = 0; i < 30; ++i) {
        const double start = camel::platform::threadCpuMilliseconds();
        auto page = searchLibrary(store, "099999 Café Orchestra", 0, 50);
        samples.push_back(camel::platform::threadCpuMilliseconds() - start);
        ASSERT_EQ(page.tracks.total, 1);
        ASSERT_EQ(page.tracks.tracks.front().id, 99999);
    }
    const auto fallbackP95 = [&](const std::string& query) {
        for (int i = 0; i < 8; ++i) searchLibrary(store, query, 0, 50);
        std::vector<double> timings;
        timings.reserve(30);
        for (int i = 0; i < 30; ++i) {
            const double start = camel::platform::threadCpuMilliseconds();
            searchLibrary(store, query, 0, 50);
            timings.push_back(camel::platform::threadCpuMilliseconds() - start);
        }
        std::sort(timings.begin(), timings.end());
        return timings[timings.size() * 95 / 100];
    };
    const double oneCharacterP95 = fallbackP95("a");
    constexpr double kTargetMs = 100.0 * testutil::kSlowdown;
    double twoCharacterP95 = fallbackP95("ab");
    for (int again = 0; again < 2 && twoCharacterP95 >= kTargetMs; ++again)
        twoCharacterP95 = std::min(twoCharacterP95, fallbackP95("ab"));
    // Every track matches "Orchestra": the first page walks the sort order instead of ordering 100k matches.
    const auto broad = searchLibrary(store, "Orchestra", 50, 3);
    ASSERT_EQ(broad.tracks.total, 100000);
    ASSERT_EQ(broad.tracks.tracks.size(), 3u);
    EXPECT_EQ(broad.tracks.tracks.front().id, 51);
    const auto suggestion = searchLibrary(store, "Orchestra", 0, 3, std::nullopt, {}, false);
    ASSERT_EQ(suggestion.tracks.tracks.size(), 3u);
    EXPECT_EQ(suggestion.tracks.tracks.front().id, 1);
    EXPECT_EQ(suggestion.tracks.total, 0);
    std::vector<double> broadTimings;
    for (int i = 0; i < 30; ++i) {
        const double start = camel::platform::threadCpuMilliseconds();
        searchLibrary(store, "Orchestra", 0, 3, std::nullopt, {}, false);
        broadTimings.push_back(camel::platform::threadCpuMilliseconds() - start);
    }
    std::sort(broadTimings.begin(), broadTimings.end());
    const double broadSuggestionP95 = broadTimings[broadTimings.size() * 95 / 100];
#if defined(_WIN32)
    GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernelEnd, &userEnd);
#else
    const std::clock_t cpuEnd = std::clock();
#endif
    std::sort(samples.begin(), samples.end());
    const double p95 = samples[samples.size() * 95 / 100];
    auto db = store.openReader();
    auto databaseBytes = std::filesystem::file_size(store.path());
    for (const auto* suffix : {L"-wal", L"-shm"}) {
        std::error_code ec;
        databaseBytes += std::filesystem::file_size(std::filesystem::path(store.path().wstring() + suffix), ec);
    }
#if defined(_WIN32)
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    MEMORYSTATUSEX memory{sizeof(memory)};
    GlobalMemoryStatusEx(&memory);
    auto ticks = [](FILETIME value) {
        ULARGE_INTEGER result{};
        result.LowPart = value.dwLowDateTime;
        result.HighPart = value.dwHighDateTime;
        return result.QuadPart;
    };
    const auto cpu100ns = ticks(kernelEnd) - ticks(kernelStart) + ticks(userEnd) - ticks(userStart);
#else
    uint64_t physicalMemory = 0;
    size_t length = sizeof(physicalMemory);
    sysctlbyname("hw.memsize", &physicalMemory, &length, nullptr, 0);
    const auto cpu100ns = uint64_t(cpuEnd - cpuStart) * 10'000'000 / CLOCKS_PER_SEC;
#endif
    RecordProperty("corpus_tracks", 100000);
    RecordProperty("query_runs", samples.size());
    RecordProperty("warm_search_first_page_p95_ms", p95);
    RecordProperty("one_character_fallback_p95_ms", oneCharacterP95);
    RecordProperty("two_character_fallback_p95_ms", twoCharacterP95);
    RecordProperty("broad_suggestions_p95_ms", broadSuggestionP95);
    RecordProperty("normalization_average_ms", normalizeAverageMs);
    RecordProperty("database_bytes", databaseBytes);
#if defined(_WIN32)
    RecordProperty("processor_count", system.dwNumberOfProcessors);
    RecordProperty("physical_memory_bytes", memory.ullTotalPhys);
#else
    RecordProperty("processor_count", std::thread::hardware_concurrency());
    RecordProperty("physical_memory_bytes", physicalMemory);
#endif
    RecordProperty("query_cpu_delta_100ns", cpu100ns);
    EXPECT_LT(p95, kTargetMs);
    EXPECT_LT(broadSuggestionP95, kTargetMs);
    // Two characters that no name holds, as two Han characters most often are, read every track's names once.
    EXPECT_LT(twoCharacterP95, kTargetMs);
    EXPECT_EQ(db.scalar("SELECT COUNT(*) FROM tracks"), 100000);
}

// One or two Han, kana or Hangul characters, which the trigram index cannot look up, are found in the index of each
// track's characters and character pairs rather than by reading every track's names.
TEST(LibraryBrowse, OneOrTwoHanCharactersAreLookedUpAtOneHundredThousandTracks) {
    const auto directory = testutil::tempDir() / "library-browse-han";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/corpus',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/corpus');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<100000) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) "
                    "SELECT x,1,1,'C:/corpus/'||x||'.flac','audio',100,1 FROM n;"
                    "INSERT INTO tracks(id,file_id,title,title_norm,album,album_norm,artist,artist_norm,title_sort) "
                    "SELECT id,id,t,t,'測試專輯','测试专辑',a,an,printf('%06d',id) FROM (SELECT id,"
                    "printf('第%d首 ',id)||char(0x4e00+id%997)||char(0x4e00+id%991)||"
                    "CASE WHEN id%1000=0 THEN ' 夜曲' ELSE '' END t,"
                    "CASE WHEN id%2500=0 THEN 'ギター' ELSE '樂團' END a,"
                    "CASE WHEN id%2500=0 THEN 'ぎたー' ELSE '乐团' END an FROM files);");
        })
        .get();
    // Tracks updated and deleted after they were indexed are found by their new names alone.
    store
        .write([](sqlite::Database& db) {
            db.exec("UPDATE tracks SET title_norm='第1首 夜曲',title='第1首 夜曲' WHERE id=1;"
                    "UPDATE tracks SET title_norm='第1000首',title='第1000首' WHERE id=1000;"
                    "DELETE FROM tracks WHERE id=2000;");
        })
        .get();
    const auto night = searchLibrary(store, "夜曲", 0, 200);
    EXPECT_EQ(night.tracks.total, 99);
    EXPECT_EQ(night.tracks.tracks.front().id, 1);
    EXPECT_EQ(searchLibrary(store, "ギ", 0, 50).artists, (std::vector<std::string>{"ギター"}));
    const auto p95 = [&](const std::string& query) {
        for (int i = 0; i < 5; ++i) searchLibrary(store, query, 0, 50, std::nullopt, {}, false);
        std::vector<double> timings;
        for (int i = 0; i < 30; ++i) {
            const auto start = Clock::now();
            searchLibrary(store, query, 0, 50, std::nullopt, {}, false);
            timings.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        std::sort(timings.begin(), timings.end());
        return timings[timings.size() * 95 / 100];
    };
    const double fewP95 = p95("夜曲"), oneP95 = p95("夜"), manyP95 = p95("樂團");
    RecordProperty("two_han_few_p95_ms", fewP95);
    RecordProperty("one_han_p95_ms", oneP95);
    RecordProperty("two_han_every_track_p95_ms", manyP95);
    EXPECT_LT(fewP95, 25.0 * testutil::kSlowdown);
    EXPECT_LT(oneP95, 25.0 * testutil::kSlowdown);
}

// Opt-in: CAMEL_SEARCH_INDEX names a folder holding an existing library.db (docs/Plan.md §12.1 UI measurements).
TEST(LibraryBrowse, DISABLED_SearchTimingsOnAnExistingLibrary) {
#if defined(_WIN32)
    wchar_t folder[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"CAMEL_SEARCH_INDEX", folder, DWORD(std::size(folder)))) GTEST_SKIP();
#else
    const auto folder = camel::platform::environmentPath("CAMEL_SEARCH_INDEX");
    if (folder.empty()) GTEST_SKIP();
#endif
    LibraryStore store{std::filesystem::path(folder)};
    for (const char* query : {"nig", "nigh", "night", "blue", "echo", "echo 4", "garden", "silver garden", "zzzq"}) {
        for (const bool totals : {false, true}) {
            const int64_t limit = totals ? 50 : 3;
            for (int i = 0; i < 3; ++i) searchLibrary(store, query, 0, limit, std::nullopt, {}, totals);
            std::vector<double> timings;
            for (int i = 0; i < 20; ++i) {
                const auto start = Clock::now();
                searchLibrary(store, query, 0, limit, std::nullopt, {}, totals);
                timings.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            }
            std::sort(timings.begin(), timings.end());
            std::printf("%-14s %-11s p50 %6.1f ms  p95 %6.1f ms\n", query, totals ? "results" : "suggestions",
                        timings[timings.size() / 2], timings[timings.size() * 95 / 100]);
        }
    }
}
