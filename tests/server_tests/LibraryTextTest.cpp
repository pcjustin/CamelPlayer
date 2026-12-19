// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <span>
#include <stdexcept>
#include <future>
#include "Common/util/Log.h"
#include "Server/Library/LibraryStore.h"
#include "Server/Library/LibraryBrowse.h"
#include "TestUtil.h"
#include "Server/Library/LibraryNames.h"
#include "Server/Library/LibraryText.h"
#include "Server/Library/LibraryViews.h"

using namespace camel::server;

TEST(LibraryText, MatchesTraditionalSimplifiedKanaWidthAndCase) {
    EXPECT_EQ(normalizeLibrarySearch("臺灣音樂 ＡＢＣ"), normalizeLibrarySearch("台湾音乐 abc"));
    EXPECT_EQ(normalizeLibrarySearch("ｶﾞﾗｽの花"), normalizeLibrarySearch("がらすの花"));
    EXPECT_EQ(normalizeLibrarySearch("カタカナ"), normalizeLibrarySearch("かたかな"));
    EXPECT_EQ(normalizeLibrarySearch("Café"), normalizeLibrarySearch("Cafe\xcc\x81"));
    EXPECT_TRUE(normalizeLibrarySearch("").empty());
}

TEST(LibraryText, NormalizesTextWindowsRejectsOrExpandsBeyondItsEstimate) {
    // U+FFFE (a byte-swapped BOM left in a tag), U+FDD0 and U+2FFFF are noncharacters NormalizeString refuses.
    EXPECT_EQ(normalizeLibrarySearch("ab\xef\xbf\xbe"
                                     "c"),
              normalizeLibrarySearch("abc"));
    EXPECT_EQ(normalizeLibrarySearch("ab\xef\xb7\x90"
                                     "c\xf0\xaf\xbf\xbf"),
              normalizeLibrarySearch("abc"));
    EXPECT_EQ(normalizeKc(u"a\xD800"
                          u"b\xDC00"),
              u"ab");
    std::u16string squares, expanded;
    for (char16_t c = 0x3300; c < 0x3358; ++c) squares += c; // each square folds to up to five katakana
    for (char16_t c : squares) expanded += normalizeKc(std::u16string(1, c));
    EXPECT_EQ(normalizeKc(squares), expanded);
    EXPECT_GT(expanded.size(), squares.size() * 3);
    EXPECT_EQ(libraryNameKey("ab\xef\xbf\xbe"
                             "c"),
              libraryNameKey("abc"));
}

TEST(LibraryText, SupportsStrokeAndBopomofoWithVersionedKeys) {
    const auto stroke = librarySortKey("一", "zh-TW");
    const auto phonetic = librarySortKey("一", "zh-TW_pronun");
    EXPECT_FALSE(stroke.empty());
    EXPECT_FALSE(phonetic.empty());
    EXPECT_FALSE(librarySortVersion("zh-TW").empty());
    EXPECT_FALSE(librarySortVersion("zh-TW_pronun").empty());
    EXPECT_EQ(stroke, librarySortKey("一", "zh-TW"));
    EXPECT_LT(stroke, librarySortKey("阿", "zh-TW"));
    EXPECT_LT(librarySortKey("阿", "zh-TW_pronun"), phonetic);
    EXPECT_THROW(librarySortKey("text", "not-a-locale"), std::invalid_argument);
    EXPECT_THROW(librarySortVersion("not-a-locale"), std::invalid_argument);
}

namespace {

std::vector<std::string> sortedIn(std::string_view locale, std::vector<std::string> titles) {
    std::ranges::reverse(titles);
    std::ranges::sort(titles, {}, [&](const std::string& title) { return librarySortKey(title, locale); });
    return titles;
}

} // namespace

TEST(LibraryText, ChineseJapaneseAndLatinTitlesKeepOneOrderOnEveryPlatform) {
    const std::vector<std::string> byStroke{"1989",       "25",     "abbey road", "Abbey Road", "Café Bleu", "Zebra",
                                            "あいみょん", "カメラ", "さくら",     "一無所有",   "八度空間",  "阿密特"};
    EXPECT_EQ(sortedIn("zh-TW", byStroke), byStroke);
    const std::vector<std::string> byBopomofo{"1989",       "25",     "abbey road", "Abbey Road", "Café Bleu", "Zebra",
                                              "あいみょん", "カメラ", "さくら",     "八度空間",   "阿密特",    "一無所有"};
    EXPECT_EQ(sortedIn("zh-TW_pronun", byBopomofo), byBopomofo);
}

TEST(LibraryText, SortKeysAreThePinnedCollationsOwn) {
    EXPECT_EQ(librarySortVersion("zh-TW"), (std::vector<uint8_t>{0x99, 0x88, 0x30, 0x00}));
    EXPECT_EQ(librarySortVersion("zh-TW_pronun"), (std::vector<uint8_t>{0x99, 0x88, 0x30, 0x00}));
    EXPECT_EQ(librarySortKey("A 一 あ", "zh-TW"),
              (std::vector<uint8_t>{0x2B, 0x04, 0x83, 0x04, 0x7D, 0x06, 0x01, 0x09, 0x01, 0xDC, 0x08, 0x00}));
    EXPECT_EQ(librarySortKey("A 一 あ", "zh-TW_pronun"),
              (std::vector<uint8_t>{0x2B, 0x04, 0xEE, 0x56, 0x04, 0x7D, 0x06, 0x01, 0x09, 0x01, 0xDC, 0x08, 0x00}));
}

TEST(LibraryText, SortTagsOfOnlyQuestionMarksGiveWayToTheName) {
    EXPECT_EQ(librarySortSource("Hirasawa, Susumu", "平沢進"), "Hirasawa, Susumu");
    EXPECT_EQ(librarySortSource("", "喜多郎"), "喜多郎");
    EXPECT_EQ(librarySortSource("？？？？", "喜多郎"), "喜多郎");
    EXPECT_EQ(librarySortSource("?? ?", "喜多郎"), "喜多郎");
    EXPECT_EQ(librarySortSource("Who?", "Who"), "Who?");
    EXPECT_EQ(librarySortSource("？？？？　Ｆｅａｔ．　？？？？", "キノシタ Feat. そらみこ"), "キノシタ Feat. そらみこ");

    const auto directory = testutil::tempDir() / "library-garbled-sort-tags";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec(
                "INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music/album');"
                "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) VALUES(1,1,1,'C:/music/1.flac','audio',1,1);"
                "INSERT INTO albums(id,folder_id,grouping_key,title,added) VALUES(1,1,'a','Silk Road',0);"
                "INSERT INTO tracks(id,file_id,album_id,title,artist,album,title_sort_tag,album_sort_tag,artist_sort_tag) "
                "VALUES(1,1,1,'Silk Road','喜多郎','Silk Road','???\?','？？','？？？？');"
                "INSERT INTO track_values(track_id,field,position,value,sort_source) VALUES(1,'artist',0,'喜多郎','？？？？');");
            updateLibraryTrackText(db, 1);
            updateLibraryAlbumText(db, 1);
        })
        .get();
    auto reader = store.openReader();
    auto track = reader.prepare("SELECT title_sort,album_sort,artist_sort FROM tracks WHERE id=1");
    ASSERT_TRUE(track.step());
    EXPECT_EQ(track.blob(0), librarySortKey("Silk Road"));
    EXPECT_EQ(track.blob(1), librarySortKey("Silk Road"));
    EXPECT_EQ(track.blob(2), librarySortKey("喜多郎"));
    auto value = reader.prepare("SELECT sort_key FROM track_values WHERE track_id=1");
    ASSERT_TRUE(value.step());
    EXPECT_EQ(value.blob(0), librarySortKey("喜多郎"));
    auto album = reader.prepare("SELECT sort_key FROM albums WHERE id=1");
    ASSERT_TRUE(album.step());
    EXPECT_EQ(album.blob(0), librarySortKey("Silk Road"));
}

TEST(LibraryText, RebuildsOnNlsVersionAndLocaleChangesWhileReadersRemainAvailable) {
    const auto directory = testutil::tempDir() / "library-r08-rebuild";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music/album');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<201) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) SELECT "
                    "x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
                    "INSERT INTO tracks(id,file_id,title,artist,album,title_sort_tag) "
                    "SELECT id,id,'臺灣音樂','カタカナ','ＡＢＣ','zzz' FROM files;"
                    "INSERT INTO track_values(track_id,field,position,value,sort_source) VALUES(1,'artist',0,'音樂','before');");
        })
        .get();
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    {
        LibraryTextIndex index(store, [&](std::string_view) {
            entered.set_value();
            released.wait();
            return std::vector<uint8_t>{1};
        });
        const auto ready = entered.get_future().wait_for(std::chrono::seconds(10));
        EXPECT_EQ(ready, std::future_status::ready);
        auto reader = store.openReader();
        EXPECT_EQ(reader.scalar("SELECT count(*) FROM tracks"), 201);
        release.set_value();
        index.waitIdle();
        auto row = reader.prepare("SELECT title,title_norm,title_sort FROM tracks WHERE id=1");
        ASSERT_TRUE(row.step());
        EXPECT_EQ(row.text(0), "臺灣音樂");
        EXPECT_EQ(row.text(1), "台湾音乐");
        EXPECT_EQ(row.blob(2), librarySortKey("zzz"));
        EXPECT_EQ(searchTracks(store, "台湾音乐", 0, 10).total, 201);
        EXPECT_EQ(searchTracks(store, "音樂", 0, 10).total, 201);
        EXPECT_EQ(searchTracks(store, "樂", 0, 10).total, 201);
        EXPECT_EQ(searchTracks(store, "ｶﾀｶﾅ", 0, 10).total, 201);
        EXPECT_EQ(searchTracks(store, "ab", 0, 10).total, 201);
    }
    store.write([](sqlite::Database& db) { db.exec("UPDATE tracks SET title_sort=X'01'"); }).get();
    {
        LibraryTextIndex index(store, [](std::string_view) { return std::vector<uint8_t>{2}; });
        index.waitIdle();
        {
            auto reader = store.openReader();
            EXPECT_EQ(reader.scalar("SELECT count(*) FROM tracks WHERE length(title_sort)>1"), 201);
            auto value = reader.prepare("SELECT value_norm,sort_key FROM track_values WHERE track_id=1");
            ASSERT_TRUE(value.step());
            EXPECT_EQ(value.text(0), "音乐");
            EXPECT_EQ(value.blob(1), librarySortKey("before"));
        }
        index.setLocale("zh-TW_pronun");
        index.waitIdle();
        auto reader = store.openReader();
        auto row = reader.prepare("SELECT title_sort FROM tracks WHERE id=1");
        ASSERT_TRUE(row.step());
        EXPECT_EQ(row.blob(0), librarySortKey("zzz", "zh-TW_pronun"));
        auto locale = reader.prepare("SELECT value FROM app_state WHERE key='sort_locale'");
        ASSERT_TRUE(locale.step());
        EXPECT_EQ(locale.text(0), "zh-TW_pronun");
    }
}

// A locale switched back before the rebuild for another has finished: every row ends with the keys of the locale chosen.
TEST(LibraryText, ALocaleSwitchedBackMidRebuildLeavesNoOtherKeys) {
    const auto directory = testutil::tempDir() / "library-locale-back";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music/album');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<20000) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) SELECT "
                    "x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
                    "INSERT INTO tracks(id,file_id,title) SELECT id,id,'臺灣音樂' FROM files;");
        })
        .get();
    const auto stroke = librarySortKey("臺灣音樂", "zh-TW"), bopomofo = librarySortKey("臺灣音樂", "zh-TW_pronun");
    ASSERT_NE(stroke, bopomofo);
    const auto count = [&](const std::vector<uint8_t>& key) {
        auto reader = store.openReader();
        auto rows = reader.prepare("SELECT count(*) FROM tracks WHERE title_sort=?");
        rows.bind(1, std::span<const uint8_t>(key));
        return rows.step() ? rows.integer(0) : 0;
    };
    LibraryTextIndex index(store, [](std::string_view) { return std::vector<uint8_t>{1}; });
    index.setLocale("zh-TW");
    index.waitIdle();
    ASSERT_EQ(count(stroke), 20000);
    index.setLocale("zh-TW_pronun");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (count(bopomofo) == 0 && std::chrono::steady_clock::now() < until) {
    }
    index.setLocale("zh-TW");
    const auto rewritten = count(bopomofo);
    ASSERT_GT(rewritten, 0);
    ASSERT_LT(rewritten, 20000) << "the rebuild finished before it was switched back";
    index.waitIdle();
    EXPECT_EQ(count(stroke), 20000);
}

// Albums listed while their sort keys are rebuilt for another locale: once the rebuild ends, the list is in the new order.
TEST(LibraryText, AlbumsListedDuringARebuildFollowTheNewOrder) {
    const auto directory = testutil::tempDir() / "library-album-rebuild";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory);
    constexpr int64_t kAlbums = 20000;
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO roots(id,path,added) VALUES(1,'C:/music',0);"
                    "INSERT INTO folders(id,root_id,path) VALUES(1,1,'C:/music/album');"
                    "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<20000) "
                    "INSERT INTO files(id,folder_id,root_id,path,kind,size,mtime) SELECT "
                    "x,1,1,'C:/music/'||x||'.flac','audio',1,1 FROM n;"
                    "INSERT INTO albums(id,folder_id,grouping_key,title,added) "
                    "SELECT id,1,'k'||id,CASE id%2 WHEN 1 THEN '一' ELSE '阿' END,0 FROM files;"
                    "INSERT INTO tracks(id,file_id,album_id,title,album) SELECT id,id,id,'t',title FROM albums;");
        })
        .get();
    const auto bopomofo = librarySortKey("一", "zh-TW_pronun");
    ASSERT_NE(librarySortKey("一", "zh-TW"), bopomofo);
    const auto order = [&] {
        std::vector<int64_t> ids;
        for (int64_t offset = 0; offset < kAlbums; offset += 500)
            for (const auto& album : browseAlbums(store, AlbumSort::Title, std::nullopt, offset, 500).albums)
                ids.push_back(album.id);
        return ids;
    };
    const auto keyOf = [&](int64_t album) {
        auto reader = store.openReader();
        auto row = reader.prepare("SELECT sort_key FROM albums WHERE id=?");
        row.bind(1, album);
        return row.step() ? row.blob(0) : std::vector<uint8_t>{};
    };
    LibraryTextIndex index(store, [](std::string_view) { return std::vector<uint8_t>{1}; });
    index.setLocale("zh-TW");
    index.waitIdle();
    ASSERT_EQ(order().front(), 1);
    index.setLocale("zh-TW_pronun");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30) * testutil::kSlowdown;
    while (keyOf(1) != bopomofo && std::chrono::steady_clock::now() < until) {
    }
    ASSERT_EQ(keyOf(1), bopomofo);
    browseAlbums(store, AlbumSort::Title, std::nullopt, 0, 1); // caches the whole order
    ASSERT_NE(keyOf(kAlbums - 1), bopomofo) << "the album keys were rebuilt before they were listed";
    index.waitIdle();
    std::vector<int64_t> expected;
    for (int64_t id = 2; id <= kAlbums; id += 2) expected.push_back(id);
    for (int64_t id = 1; id < kAlbums; id += 2) expected.push_back(id);
    EXPECT_EQ(order(), expected);
}

// Nothing in the Server waits on the index, so a rebuild that fails says so in the log.
TEST(LibraryText, ARebuildThatFailsIsLogged) {
    const auto directory = testutil::tempDir() / "library-text-failure";
    std::filesystem::remove_all(directory);
    LibraryStore store(directory / "db");
    camel::log::init(directory / "logs", "text");
    {
        LibraryTextIndex index(store, [](std::string_view) -> std::vector<uint8_t> {
            throw std::runtime_error("no sorting version for the locale");
        });
        EXPECT_THROW(index.waitIdle(), std::runtime_error);
    }
    camel::log::init(testutil::tempDir() / "log-after-tests", "test");
    std::string text;
    for (const auto& entry : std::filesystem::directory_iterator(directory / "logs")) {
        std::ifstream input(entry.path());
        text += std::string(std::istreambuf_iterator<char>(input), {});
    }
    EXPECT_NE(text.find("no sorting version for the locale"), std::string::npos) << text;
}
