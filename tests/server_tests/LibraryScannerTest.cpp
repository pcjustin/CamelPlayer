// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <fstream>
#include <algorithm>
#include <regex>
#include <thread>
#if defined(_WIN32)
#include <wil/resource.h>
#include <aclapi.h>
#include <cfapi.h>

#pragma comment(lib, "cldapi.lib")
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/tpropertymap.h>

#include "Common/util/FolderWalk.h"
#include "Server/Library/LibraryBrowse.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"
#include "Server/Library/LibraryText.h"
#include "Common/Version.h"
#include "Engine/decode/IDecoder.h"
#include "Engine/decode/FormatProbe.h"
#include "DsdFixture.h"
#include "LameFixture.h"
#include "Common/platform/Files.h"
#include "Common/platform/FolderWatch.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "TestUtil.h"
#if defined(__APPLE__)
#include "Server/Library/LibraryIdentity.h"
#include "MacDiskImage.h"
#endif

using namespace camel::server;
namespace fs = std::filesystem;

namespace {

class LibraryScannerTest : public ::testing::Test {
protected:
    fs::path dir;
    void SetUp() override {
        dir = testutil::tempDir() / "scanner" / ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(dir);
        fs::create_directories(dir / "music" / "album");
    }
    fs::path audio(const char* name = "one.flac") {
        const auto dest = dir / "music" / "album" / name;
        fs::copy_file(testutil::testFile("16-44.1k"), dest, fs::copy_options::overwrite_existing);
        return dest;
    }
#if defined(_WIN32)
    // A folder held with no sharing cannot be listed, which leaves a scan incomplete until it is let go.
    wil::unique_handle heldFolder() const {
        const auto folder = dir / "music" / "held";
        fs::create_directories(folder);
        return wil::unique_handle(
            CreateFileW(folder.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    }
#endif
    static int64_t count(LibraryStore& store, const char* sql = "SELECT COUNT(*) FROM files WHERE available=1") {
        return store.openReader().scalar(sql).value();
    }
    static bool waitFor(const std::function<bool()>& check, std::chrono::seconds limit = std::chrono::seconds(30)) {
        const auto end = std::chrono::steady_clock::now() + limit;
        do {
            if (check()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        } while (std::chrono::steady_clock::now() < end);
        return false;
    }
};

TEST_F(LibraryScannerTest, AnUntitledTrackIsFoundAndSortedByItsFilesName) {
    const auto file = audio("Quiet Harbour.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE coalesce(title,'')=''"), 1);
    const auto found = searchLibrary(store, "Quiet Harbour", 0, 10).tracks;
    ASSERT_EQ(found.tracks.size(), 1U);
    EXPECT_EQ(found.tracks.front().title, "Quiet Harbour");
    EXPECT_EQ(searchLibrary(store, "qu", 0, 10).tracks.total, 1);
    auto reader = store.openReader();
    auto row = reader.prepare("SELECT title_sort FROM tracks");
    ASSERT_TRUE(row.step());
    EXPECT_EQ(row.blob(0), librarySortKey("Quiet Harbour", "zh-TW"));

    fs::rename(file, file.parent_path() / "Loud Station.flac");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(searchLibrary(store, "Quiet Harbour", 0, 10).tracks.total, 0);
    EXPECT_EQ(searchLibrary(store, "Loud Station", 0, 10).tracks.total, 1);
}

TEST_F(LibraryScannerTest, NormalizesAliasesAndOverlappingRootsInBothOrders) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto child = scanner.addRoot(dir / "music" / "album");
    EXPECT_TRUE(scanner.scan(child).complete);
    const auto parent = scanner.addRoot(dir / "music");
    EXPECT_NE(child, parent);
    EXPECT_EQ(scanner.addRoot(dir / "music" / "." / "album" / ".."), parent);
    EXPECT_EQ(scanner.addRoot(dir / "music" / "album"), parent);
    EXPECT_TRUE(scanner.scan(parent).complete);
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM roots WHERE removed IS NULL"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
    EXPECT_THROW(scanner.scan(child), std::invalid_argument);
    EXPECT_THROW(scanner.addRoot(dir / "missing"), std::runtime_error);
    EXPECT_THROW(scanner.addRoot(dir / "music" / "album" / "one.flac"), std::invalid_argument);
}

// The work that waits for the library's files to change, such as fingerprinting, is not woken by a scan that found
// nothing new.
#if defined(_WIN32)
TEST_F(LibraryScannerTest, AWholeDriveIsALibraryFolder) {
    audio();
    const auto drive = fs::absolute(dir).root_path();
    LibraryStore store(dir / "library.db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(drive);
    EXPECT_EQ(scanner.addRoot(dir / "music"), root);
    const auto shown = libraryRoots(store);
    ASSERT_EQ(shown.size(), 1u);
    EXPECT_EQ(shown.front().name, camel::utf8Of(drive.root_name()));
    const auto report = scanner.scan(root, {}, {spelledLibraryPath(fs::absolute(dir) / "music")});
    EXPECT_TRUE(report.online);
    EXPECT_TRUE(report.complete) << (report.diagnostics.empty() ? "" : report.diagnostics.front());
    ASSERT_EQ(count(store), 1);
    const auto key = camel::pathFromUtf8(shown.front().path);
    EXPECT_FALSE(camel::platform::storageIdentity(key).empty());
    EXPECT_EQ(camel::platform::storageIdentity(key), camel::platform::storageIdentity(drive));
    EXPECT_TRUE(camel::platform::stateOf(key).folder);
    camel::platform::FolderWatch watch(key);
    EXPECT_TRUE(watch.start());
}

TEST_F(LibraryScannerTest, MusicInTheRecycleBinIsNotInTheLibrary) {
    const auto deleted = dir / "music" / "$RECYCLE.BIN" / "S-1-5-21";
    fs::create_directories(deleted);
    fs::copy_file(testutil::testFile("16-44.1k"), deleted / "$R1.flac");
    audio();
    LibraryStore store(dir / "library.db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    EXPECT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 1);
    EXPECT_TRUE(scanner.scan(root, {}, {spelledLibraryPath(fs::absolute(deleted))}).complete);
    EXPECT_EQ(count(store), 1);
}
#endif

TEST_F(LibraryScannerTest, AScanThatChangedNothingLeavesTheFilesUnchanged) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto settled = store.fileChanges();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(store.fileChanges(), settled);
}

#if defined(__APPLE__)
TEST_F(LibraryScannerTest, FilesInTheMacsTrashAreNotOfTheLibrary) {
    const auto kept = audio("kept.flac"), thrown = audio("thrown.flac");
    const auto home = dir / "music" / ".Trash", volume = dir / "music" / ".Trashes" / "501";
    for (const auto& trash : {home, volume}) {
        fs::create_directories(trash);
        fs::copy_file(kept, trash / "old.flac");
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 2);
    fs::rename(thrown, home / "thrown.flac");
    ASSERT_TRUE(scanner.scan(root, {}, {home, volume, thrown.parent_path()}).complete);
    EXPECT_EQ(count(store), 1);
}
#endif

// While a cover the window asked for is read, the scan starts no new work; once the request ends it goes on.
TEST_F(LibraryScannerTest, AScanWaitsWhileACoverIsRead) {
    audio("one.flac");
    audio("two.flac");
    LibraryStore store(dir / "db");
    std::atomic<bool> coverRead = true;
    LibraryScanner scanner(store, [&] { return coverRead.load(); });
    const auto root = scanner.addRoot(dir / "music");
    auto scan = std::async(std::launch::async, [&] { return scanner.scan(root); });
    EXPECT_EQ(scan.wait_for(std::chrono::milliseconds(800)), std::future_status::timeout);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 0);
    coverRead = false;
    EXPECT_TRUE(scan.get().complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 2);
}

// A queued library file is found by its spelling, without opening it on a share.
TEST_F(LibraryScannerTest, ASpelledPathMatchesTheStoredKey) {
    const auto file = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    auto reader = store.openReader();
    auto stored = reader.prepare("SELECT path FROM files WHERE kind='audio'");
    ASSERT_TRUE(stored.step());
    EXPECT_EQ(camel::utf8Of(spelledLibraryPath(file)), stored.text(0));
    EXPECT_EQ(spelledLibraryPath(file), canonicalLibraryPath(file));
#if defined(_WIN32)
    EXPECT_EQ(spelledLibraryPath(dir / "music" / "ALBUM" / ".." / "album" / "One.FLAC"), canonicalLibraryPath(file));
#endif
    EXPECT_EQ(spelledLibraryPath(canonicalLibraryPath(file)), canonicalLibraryPath(file));
#if defined(_WIN32)
    EXPECT_EQ(spelledLibraryPath(LR"(\\Tachikoma\Music/日本\A\..\B.mp3)"), fs::path(LR"(\\?\unc\tachikoma\music\日本\b.mp3)"));
    EXPECT_EQ(spelledLibraryPath(L"C:/Music/A.flac"), fs::path(LR"(\\?\c:\music\a.flac)"));
#endif
}

#ifndef _WIN32
TEST_F(LibraryScannerTest, KeysKeepTheSpellingOnDisk) {
    const auto folder = dir / "music" / "Mixed Case";
    fs::create_directories(folder);
    fs::copy_file(testutil::testFile("16-44.1k"), folder / "Track One.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "MUSIC");
    ASSERT_TRUE(scanner.scan(root).complete);
    auto reader = store.openReader();
    const auto text = [&](const std::string& sql) {
        auto row = reader.prepare(sql);
        return row.step() ? row.text(0) : std::string{};
    };
    EXPECT_EQ(text("SELECT path FROM roots WHERE id=" + std::to_string(root)), camel::utf8Of(dir / "music"));
    const auto file = folder / "Track One.flac";
    EXPECT_EQ(text("SELECT path FROM files WHERE kind='audio'"), camel::utf8Of(file));
    EXPECT_EQ(canonicalLibraryPath(dir / "music" / "mixed case" / "track one.flac"), file);
    EXPECT_EQ(spelledLibraryPath(file), file);
}
#endif

// A queued library file shows under the spelling the scan stored, which is the one on disk, without asking the disk.
TEST_F(LibraryScannerTest, AStoredPathKeepsTheOnDiskSpelling) {
    const auto folder = dir / "music" / "Disc A" / "Live At Budokan";
    fs::create_directories(folder);
    fs::copy_file(testutil::testFile("16-44.1k"), folder / "01 Opening Theme.FLAC");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "Root Track.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    auto reader = store.openReader();
    auto files = reader.prepare("SELECT id,path FROM files WHERE kind='audio'");
    int checked = 0;
    while (files.step()) {
        const auto stored = libraryStoredPath(reader, files.integer(0));
        ASSERT_TRUE(stored) << files.text(1);
        EXPECT_EQ(*stored, libraryDisplayPath(files.text(1)));
        ++checked;
    }
    EXPECT_EQ(checked, 2);
    EXPECT_FALSE(libraryStoredPath(reader, 999999));
}

TEST_F(LibraryScannerTest, ACompactDateYieldsItsYear) {
    const auto file = audio();
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("DATE", TagLib::StringList("20200501"));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    EXPECT_EQ(count(store, "SELECT year FROM tracks"), 2020);
}

// An album's year is the one most of its tracks give, not its last track's: a track without a date, or with another, at
// its end does not move the album in the year order.
TEST_F(LibraryScannerTest, AnAlbumsYearIsTheOneMostOfItsTracksGive) {
    const auto tagged = [&](const char* name, int number, const char* date) {
        const auto file = audio(name);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList("Years"));
        values.insert("TRACKNUMBER", TagLib::StringList(TagLib::String::number(number)));
        if (*date) values.insert("DATE", TagLib::StringList(date));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    };
    tagged("one.flac", 1, "2001");
    tagged("two.flac", 2, "2001");
    tagged("three.flac", 3, "");
    tagged("four.flac", 4, "1979");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    ASSERT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 1);
    EXPECT_EQ(count(store, "SELECT year FROM albums"), 2001);
}

// A track without a disc number is on the first disc, not before it: an album whose files only partly carry one lists
// and plays in its track order.
TEST_F(LibraryScannerTest, ATrackWithoutADiscNumberIsOnTheFirstDisc) {
    const auto tagged = [&](const char* name, const char* title, int number, const char* disc) {
        const auto file = audio(name);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList("Discs"));
        values.insert("TITLE", TagLib::StringList(title));
        values.insert("TRACKNUMBER", TagLib::StringList(TagLib::String::number(number)));
        if (*disc) values.insert("DISCNUMBER", TagLib::StringList(disc));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    };
    tagged("a.flac", "First", 1, "1");
    tagged("b.flac", "Second", 2, "1");
    tagged("c.flac", "Third", 3, "");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto album = store.openReader().scalar("SELECT id FROM albums");
    ASSERT_TRUE(album);
    std::vector<std::string> titles;
    for (const auto& track : albumDetail(store, *album).tracks) titles.push_back(track.title);
    EXPECT_EQ(titles, (std::vector<std::string>{"First", "Second", "Third"}));
}

// The totals come from TOTALTRACKS and TOTALDISCS as well as from TRACKTOTAL and DISCTOTAL, both of which taggers write.
TEST_F(LibraryScannerTest, TotalsAreReadUnderEitherName) {
    const auto file = audio();
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("TRACKNUMBER", TagLib::StringList("3"));
        values.insert("TOTALTRACKS", TagLib::StringList("12"));
        values.insert("DISCNUMBER", TagLib::StringList("1"));
        values.insert("TOTALDISCS", TagLib::StringList("2"));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    EXPECT_EQ(count(store, "SELECT track_total FROM tracks"), 12);
    EXPECT_EQ(count(store, "SELECT disc_total FROM tracks"), 2);
}

TEST_F(LibraryScannerTest, TagValuesLoseSurroundingBlanksAndBlankValuesAreSkipped) {
    const auto file = audio();
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("TITLE", TagLib::StringList(TagLib::String("\t Title \r\n", TagLib::String::UTF8)));
        TagLib::StringList artists(TagLib::String(" Dragon Ash", TagLib::String::UTF8));
        artists.append(TagLib::String("\xE3\x80\x80", TagLib::String::UTF8));
        artists.append(TagLib::String("\tステファニー\xE3\x80\x80", TagLib::String::UTF8));
        values.insert("ARTIST", artists);
        values.insert("COMPOSER", TagLib::StringList(TagLib::String("   ", TagLib::String::UTF8)));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    auto db = store.openReader();
    auto title = db.prepare("SELECT title FROM tracks");
    ASSERT_TRUE(title.step());
    EXPECT_EQ(title.text(0), "Title");
    auto artists = db.prepare("SELECT value FROM track_values WHERE field='artist' ORDER BY position");
    std::vector<std::string> names;
    while (artists.step()) names.push_back(artists.text(0));
    EXPECT_EQ(names, (std::vector<std::string>{"Dragon Ash", "ステファニー"}));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM track_values WHERE field='composer'"), 0);
}

TEST_F(LibraryScannerTest, TagsHoldingNoncharactersAreIndexed) {
    const auto file = audio();
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("TITLE", TagLib::StringList(TagLib::String("Ti\xEF\xBF\xBEtle", TagLib::String::UTF8)));
        values.insert("ARTIST", TagLib::StringList(TagLib::String("Art\xEF\xB7\x90ist", TagLib::String::UTF8)));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE title_norm='title' AND artist_norm='artist'"), 1);
}

TEST_F(LibraryScannerTest, ReadsTagsValuesFormatAndEmbeddedCoverAndSkipsUnchangedMetadata) {
    const auto file = audio();
    {
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("TITLE", TagLib::StringList(TagLib::String("測試", TagLib::String::UTF8)));
        values.insert("TITLESORT", TagLib::StringList("Sort title"));
        values.insert("ALBUM", TagLib::StringList("Album"));
        values.insert("ALBUMARTIST", TagLib::StringList("Album artist"));
        TagLib::StringList artists("First");
        artists.append("Second");
        values.insert("ARTIST", artists);
        TagLib::StringList artistSorts("Z first");
        artistSorts.append("A second");
        values.insert("ARTISTSORT", artistSorts);
        values.insert("TRACKNUMBER", TagLib::StringList("2/10"));
        values.insert("DISCNUMBER", TagLib::StringList("1/2"));
        values.insert("DATE", TagLib::StringList("2024-10-23"));
        values.insert("DISCTOTAL", TagLib::StringList("invalid"));
        values.insert("LYRICS", TagLib::StringList("Words"));
        values.insert("REPLAYGAIN_TRACK_GAIN", TagLib::StringList("-3.5 dB"));
        tags.setProperties(values);
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/png");
        picture->setData(TagLib::ByteVector("png", 3));
        tags.addPicture(picture);
        ASSERT_TRUE(tags.save());
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    const auto first = scanner.scan(root);
    ASSERT_TRUE(first.complete);
    EXPECT_EQ(first.updated, 1);
    auto db = store.openReader();
    auto row = db.prepare("SELECT title,format,sample_rate,bits_per_sample,channels,total_frames,embedded_cover,lyrics,"
                          "track_number,track_total,disc_total,rg_track_gain,year,title_sort,title_norm FROM tracks");
    ASSERT_TRUE(row.step());
    EXPECT_EQ(row.text(0), "測試");
    EXPECT_EQ(row.text(1), "flac");
    EXPECT_EQ(row.integer(2), 44100);
    EXPECT_EQ(row.integer(3), 16);
    EXPECT_EQ(row.integer(4), 2);
    EXPECT_EQ(row.integer(5), 88200);
    EXPECT_EQ(row.integer(6), 1);
    EXPECT_EQ(row.text(7), "embedded");
    EXPECT_EQ(row.integer(8), 2);
    EXPECT_EQ(row.integer(9), 10);
    EXPECT_EQ(row.integer(10), 2);
    EXPECT_DOUBLE_EQ(row.real(11), -3.5);
    EXPECT_EQ(row.integer(12), 2024);
    EXPECT_EQ(row.blob(13), librarySortKey("Sort title"));
    EXPECT_EQ(row.text(14), "测试");
    auto sortedValues = db.prepare("SELECT sort_key FROM track_values WHERE field='artist' ORDER BY position");
    ASSERT_TRUE(sortedValues.step());
    EXPECT_EQ(sortedValues.blob(0), librarySortKey("Z first"));
    ASSERT_TRUE(sortedValues.step());
    EXPECT_EQ(sortedValues.blob(0), librarySortKey("A second"));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM track_values WHERE field='artist'"), 2);
    auto albumDb = store.openReader();
    auto album = albumDb.prepare("SELECT a.title,a.album_artist,t.album_id,c.source,a.disc_count FROM tracks t "
                                 "JOIN albums a ON a.id=t.album_id LEFT JOIN covers c ON c.id=a.cover_id");
    ASSERT_TRUE(album.step());
    EXPECT_EQ(album.text(0), "Album");
    EXPECT_EQ(album.text(1), "Album artist");
    EXPECT_EQ(album.text(3), "embedded");
    EXPECT_EQ(album.integer(4), 2);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 1);
    EXPECT_EQ(scanner.scan(root).updated, 0);
    {
        std::ofstream cover(dir / "music" / "album" / "cover.jpg", std::ios::binary);
        cover << "folder cover";
    }
    ASSERT_TRUE(scanner.scan(root).complete);
    auto coverDb = store.openReader();
    auto cover = coverDb.prepare("SELECT c.source FROM albums a JOIN covers c ON c.id=a.cover_id");
    ASSERT_TRUE(cover.step());
    EXPECT_EQ(cover.text(0), "folder");
    store.write([](sqlite::Database& w) { w.exec("INSERT INTO stats(file_id,rating) SELECT id,5 FROM files"); }).get();
    {
        TagLib::FLAC::File tags(file.c_str());
        tags.tag()->setTitle("Changed title");
        ASSERT_TRUE(tags.save());
    }
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
    EXPECT_EQ(scanner.scan(root).updated, 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE title='Changed title'"), 1);
    EXPECT_EQ(count(store, "SELECT rating FROM stats"), 5);
}

// In one folder, tracks of an album without an album artist join those whose album artist is one name: a tag left out
// does not disagree, and the album showed twice, once under each track's artist (OP-R137). Where the album artists the
// tracks give differ, nothing is joined.
TEST_F(LibraryScannerTest, TracksWithoutAnAlbumArtistJoinTheOneTheirAlbumGives) {
    const auto one = dir / "music" / "your name";
    const auto two = dir / "music" / "mixed";
    fs::create_directories(one);
    fs::create_directories(two);
    const auto addTrack = [&](const fs::path& path, const char* albumName, const char* artist, const char* albumArtist) {
        fs::copy_file(testutil::testFile("16-44.1k"), path);
        TagLib::FLAC::File tags(path.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(albumName));
        values.insert("ARTIST", TagLib::StringList(artist));
        if (*albumArtist) values.insert("ALBUMARTIST", TagLib::StringList(albumArtist));
        ASSERT_TRUE(tags.setProperties(values).isEmpty());
        ASSERT_TRUE(tags.save());
    };
    addTrack(one / "1.flac", "Kimi no Na wa", "RADWIMPS", "RADWIMPS");
    addTrack(one / "2.flac", "Kimi no Na wa", "RADWIMPS feat. Toko Miura", "");
    addTrack(one / "3.flac", "Kimi no Na wa", "RADWIMPS", "");
    addTrack(two / "1.flac", "Split", "A", "Album Artist A");
    addTrack(two / "2.flac", "Split", "B", "Album Artist B");
    addTrack(two / "3.flac", "Split", "C", "");

    LibraryStore store(dir / "library.db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    auto db = store.openReader();
    auto kimi = db.prepare("SELECT a.album_artist,COUNT(t.id) FROM albums a JOIN tracks t ON t.album_id=a.id "
                           "WHERE a.title='Kimi no Na wa' GROUP BY a.id");
    ASSERT_TRUE(kimi.step());
    EXPECT_EQ(kimi.text(0), "RADWIMPS");
    EXPECT_EQ(kimi.integer(1), 3);
    EXPECT_FALSE(kimi.step()) << "one album, not one per album artist given or left out";
    EXPECT_EQ(db.scalar("SELECT COUNT(*) FROM albums WHERE title='Split'").value(), 3) << "album artists that differ";
}

TEST_F(LibraryScannerTest, GroupsDiscFoldersButKeepsEditionsSeparate) {
    const auto cd1 = dir / "music" / "album" / "CD1";
    const auto cd2 = dir / "music" / "album" / "CD2";
    const auto edition = dir / "music" / "album-remaster";
    fs::create_directories(cd1);
    fs::create_directories(cd2);
    fs::create_directories(edition);
    const auto addTrack = [&](const fs::path& path, const char* albumName, const char* artist) {
        fs::copy_file(testutil::testFile("16-44.1k"), path);
        TagLib::FLAC::File tags(path.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(albumName));
        values.insert("ARTIST", TagLib::StringList(artist));
        ASSERT_TRUE(tags.setProperties(values).isEmpty());
        ASSERT_TRUE(tags.save());
    };
    addTrack(cd1 / "one.flac", "CD1 Collection [Disc 1]", "Artist One");
    addTrack(cd2 / "two.flac", "CD1 Collection [Disc 2]", "Artist Two");
    addTrack(edition / "three.flac", "CD1 Collection", "Artist One");

    LibraryStore store(dir / "library.db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    auto db = store.openReader();
    EXPECT_EQ(db.scalar("SELECT COUNT(*) FROM albums WHERE title='CD1 Collection'").value(), 2);
    auto merged = db.prepare("SELECT a.album_artist,COUNT(t.id) FROM albums a JOIN tracks t ON t.album_id=a.id "
                             "WHERE a.title='CD1 Collection' GROUP BY a.id ORDER BY COUNT(t.id) DESC");
    ASSERT_TRUE(merged.step());
    EXPECT_EQ(merged.text(0), "Various Artists");
    EXPECT_EQ(merged.integer(1), 2);
    auto discs = db.prepare("SELECT t.disc_number FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.path LIKE ?");
    discs.bind(1, "%one.flac");
    ASSERT_TRUE(discs.step());
    EXPECT_EQ(discs.integer(0), 1);
    discs.reset();
    discs.bind(1, "%two.flac");
    ASSERT_TRUE(discs.step());
    EXPECT_EQ(discs.integer(0), 2);
}

TEST_F(LibraryScannerTest, IndexesSidecarsAndEnforcesContentAndDepthScope) {
    audio("renamed.mp3"); // content decides the codec
    for (const char* name : {"disc.cue", "cover.JPG", "words.lrc", "ignored.txt", "ignored.ogg"})
        std::ofstream(dir / "music" / "album" / name) << "test";
    std::ofstream(dir / "music" / "album" / "invalid.flac") << "not audio";
    const camel::audio::testaudio::GenSpec spec{"32bit", 44100, 32, 2, 0.05};
    camel::audio::testaudio::writeFlac(dir / "music" / "album" / "32.flac", spec);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(dir / "music"));
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.updated, 1);
    EXPECT_EQ(report.diagnostics.size(), 2);
    EXPECT_EQ(count(store), 6);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE format='flac'"), 1);
}

TEST_F(LibraryScannerTest, FlacMetadataDoesNotOpenAPlaybackDecoder) {
    using namespace camel::audio;
    audio();
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::atomic<int> opens = 0;
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        ++opens;
        return original(path, format);
    });
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    EXPECT_EQ(opens.load(), 0);
    EXPECT_EQ(count(store, "SELECT total_frames FROM tracks"), 88200);
}

TEST_F(LibraryScannerTest, FlacMetadataSkipsLargeArtworkAndRejectsTruncatedBlocks) {
    const auto path = audio();
    {
        TagLib::FLAC::File tags(path.c_str());
        auto* picture = new TagLib::FLAC::Picture;
        picture->setType(TagLib::FLAC::Picture::FrontCover);
        picture->setMimeType("image/png");
        picture->setData(TagLib::ByteVector(8 << 20, 'x'));
        tags.addPicture(picture);
        tags.tag()->setTitle("Large cover");
        ASSERT_TRUE(tags.save());
    }
    const auto truncated = path.parent_path() / "truncated.flac";
    fs::copy_file(path, truncated);
    fs::resize_file(truncated, 64);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(dir / "music"));
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.diagnostics.size(), 1u);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE embedded_cover=1 AND title='Large cover' AND total_frames=88200"),
              1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
}

TEST_F(LibraryScannerTest, ExternalArtworkIsIndexedWithoutReadingItsPayload) {
    audio();
    const auto cover = dir / "music" / "album" / "cover.jpg";
    {
        std::ofstream output(cover, std::ios::binary);
        const std::string bytes(8 << 20, 'x');
        output.write(bytes.data(), std::streamsize(bytes.size()));
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
#if defined(_WIN32)
    IO_COUNTERS before{}, after{};
    ASSERT_TRUE(GetProcessIoCounters(GetCurrentProcess(), &before));
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_TRUE(GetProcessIoCounters(GetCurrentProcess(), &after));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM covers WHERE source='folder'"), 1);
    EXPECT_LT(after.ReadTransferCount - before.ReadTransferCount, 2ull << 20);
#else
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM covers WHERE source='folder'"), 1);
#endif
}

TEST_F(LibraryScannerTest, Mp3MetadataUsesDeclaredLengthsAndEstimatesTheRestWithoutReadingThem) {
    using namespace camel::audio;
    using namespace camel::audio::testaudio;
    const auto pcm = makeSignal({"short", 44100, 16, 2, 10.0});
    for (const bool header : {true, false}) {
        const auto path = dir / "music" / "album" / (header ? "tagged.mp3" : "plain.mp3");
        testutil::writeMp3(path, pcm, 44100, 16, 2, header);
#if defined(_WIN32)
        IO_COUNTERS before{}, after{};
        ASSERT_TRUE(GetProcessIoCounters(GetCurrentProcess(), &before));
        bool estimated = !header;
        const auto info = probeMp3Info(path, estimated);
        ASSERT_TRUE(GetProcessIoCounters(GetCurrentProcess(), &after));
        EXPECT_LT(after.ReadTransferCount - before.ReadTransferCount, fs::file_size(path) / 2);
#else
        bool estimated = !header;
        const auto info = probeMp3Info(path, estimated);
#endif
        EXPECT_EQ(estimated, !header);
        // Playback learns the exact length by the end of the file.
        auto decoder = openDecoder(path);
        std::vector<int32_t> buffer(size_t(4096) * 2);
        while (decoder->read(buffer.data(), 4096)) {
        }
        const auto exact = decoder->info().totalFrames;
        if (header)
            EXPECT_EQ(info.totalFrames, exact);
        else
            EXPECT_NEAR(double(info.totalFrames), double(exact), exact * 0.02);
        EXPECT_EQ(info.sampleRate, 44100u);
        EXPECT_EQ(info.channels, 2u);
        EXPECT_EQ(info.bitsPerSample, 24u);
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks t JOIN files f ON f.id=t.file_id "
                           "WHERE f.path LIKE '%plain.mp3' AND t.length_estimated=1"),
              1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE length_estimated=1"), 1);
    const auto plain = count(store, "SELECT id FROM files WHERE path LIKE '%plain.mp3'");
    const auto revision = count(store, "SELECT value FROM library_revision WHERE id=1");
    scanner.recordExactLength(plain, 48000, 1);
    scanner.recordExactLength(plain, 44100, 441000);
    store.write([](sqlite::Database&) {}).get();
    const auto corrected = "SELECT total_frames FROM tracks WHERE length_estimated=0 AND file_id=" + std::to_string(plain);
    EXPECT_EQ(count(store, corrected.c_str()), 441000);
    const auto recorded = count(store, "SELECT value FROM library_revision WHERE id=1");
    EXPECT_GT(recorded, revision);
    scanner.recordExactLength(plain, 44100, 441000);
    store.write([](sqlite::Database&) {}).get();
    EXPECT_EQ(count(store, "SELECT value FROM library_revision WHERE id=1"), recorded); // nothing written again
    // A header can declare a length the stream does not hold; what playback measured replaces it.
    const auto tagged = count(store, "SELECT id FROM files WHERE path LIKE '%tagged.mp3'");
    scanner.recordExactLength(tagged, 44100, 441001);
    store.write([](sqlite::Database&) {}).get();
    EXPECT_EQ(count(store, ("SELECT total_frames FROM tracks WHERE file_id=" + std::to_string(tagged)).c_str()), 441001);
}

// A file another program holds (an antivirus, a backup tool) cannot be read, but the folders were listed through: what
// the scan found missing is still marked so.
TEST_F(LibraryScannerTest, AFileThatCannotBeReadLeavesTheScanComplete) {
    const auto gone = audio("gone.flac");
    audio("kept.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    fs::remove(gone);
    const auto held = audio("held.flac");
#if defined(_WIN32)
    wil::unique_handle handle(CreateFileW(held.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    ASSERT_TRUE(handle);
#else
    fs::permissions(held, fs::perms::none);
#endif
    const auto report = scanner.scan(root);
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.diagnostics.size(), 1u);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE path LIKE '%gone.flac' AND available=1"), 0);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE path LIKE '%kept.flac' AND available=1"), 1);
#if defined(_WIN32)
    handle.reset();
#else
    fs::permissions(held, fs::perms::owner_read | fs::perms::owner_write);
#endif
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE path LIKE '%held.flac' AND available=1"), 1);
}

// A share that stops answering fails every file and folder the scan reaches after it, 2,399 of them on the owner's NAS
// (OP-R21): the report says so once, with how many were left unread, instead of naming each.
TEST_F(LibraryScannerTest, ARootLostDuringTheScanIsReportedOnceWithWhatWasLeftUnread) {
    for (int folder = 0; folder < 6; ++folder) {
        const auto album = dir / "music" / ("album" + std::to_string(folder));
        fs::create_directories(album);
        for (int file = 0; file < 20; ++file)
            fs::copy_file(testutil::testFile("16-44.1k"), album / (std::to_string(file) + ".flac"));
    }
    const auto music = dir / "music", away = dir / "music-gone";
    std::atomic<int> calls = 0;
    std::atomic<bool> hold = false;
    std::future<bool> moved;
    LibraryStore store(dir / "db");
    // Asked as the scan hands out work and while it reads each file: partway through, the readers are held back with no
    // file open, as the covers shown hold them, and the root goes.
    LibraryScanner scanner(store, [&] {
        if (++calls == 30) {
            hold = true;
            moved = std::async(std::launch::async, [&] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
#if defined(_WIN32)
                while (!MoveFileW(music.c_str(), away.c_str()) && std::chrono::steady_clock::now() < until)
#else
                std::error_code error;
                while ((fs::rename(music, away, error), error) && std::chrono::steady_clock::now() < until)
#endif
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                hold = false;
                return fs::exists(away);
            });
        }
        return hold.load();
    });
    const auto report = scanner.scan(scanner.addRoot(music));
    ASSERT_TRUE(moved.valid());
    ASSERT_TRUE(moved.get());
    EXPECT_FALSE(report.online);
    EXPECT_FALSE(report.complete);
    ASSERT_EQ(report.diagnostics.size(), 1u);
    std::smatch counts;
    ASSERT_TRUE(std::regex_search(report.diagnostics.front(), counts, std::regex(R"((\d+) files and (\d+) folders left unread)")))
        << report.diagnostics.front();
    EXPECT_GT(std::stoul(counts[1]) + std::stoul(counts[2]), 1u) << report.diagnostics.front();
}

#if defined(_WIN32)
TEST_F(LibraryScannerTest, UnchangedScanKeepsTheBrowseRevisionAndDerivedWorkResumesAfterFailure) {
    const auto path = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto revision = count(store, "SELECT value FROM library_revision WHERE id=1");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT value FROM library_revision WHERE id=1"), revision);
    {
        TagLib::FLAC::File tags(path.c_str());
        tags.tag()->setAlbum("Changed album");
        ASSERT_TRUE(tags.save());
    }
    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(2));
    auto handle = heldFolder();
    ASSERT_TRUE(handle);
    EXPECT_FALSE(scanner.scan(root).complete);
    handle.reset();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums WHERE title='Changed album'"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM app_state WHERE key LIKE 'library_derived_dirty:%'"), 0);
}
#endif

TEST_F(LibraryScannerTest, AnAllTagsRereadKeepsIdentityAndFingerprint) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto title = [&] {
        auto reader = store.openReader();
        auto row = reader.prepare("SELECT title FROM tracks");
        return row.step() ? row.text(0) : std::string{};
    };
    const std::string tagged = title();
    const auto file = count(store, "SELECT id FROM files WHERE kind='audio'");
    store
        .write(
            [](sqlite::Database& db) { db.exec("UPDATE tracks SET title='Stale'; UPDATE files SET content_hash=zeroblob(32)"); })
        .get();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(title(), "Stale"); // an unchanged file is not read again

    requestMetadataReread(store);
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(title(), tagged);
    EXPECT_EQ(count(store, "SELECT id FROM files WHERE kind='audio'"), file);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE length(content_hash)=32"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM app_state WHERE key LIKE 'library_reread:%'"), 0);
}

// An audio file without a track is one an earlier version refused; a newer one may read it, such as ADPCM WAV files.
TEST_F(LibraryScannerTest, AFileRefusedBeforeIsReadAgainOncePerVersion) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    // The Server records its own version, which a project without CAMEL_VERSION would spell as the macro's name.
    auto reader = store.openReader();
    auto stored = reader.prepare("SELECT value FROM app_state WHERE key LIKE 'library_refused_read:%'");
    ASSERT_TRUE(stored.step());
    EXPECT_TRUE(std::regex_match(stored.text(0), std::regex(R"(\d+\.\d+\.\d+)"))) << stored.text(0);
    const auto refuse = [&](const char* version) {
        store
            .write([&](sqlite::Database& db) {
                db.exec("DELETE FROM tracks");
                db.prepare("UPDATE app_state SET value=? WHERE key LIKE 'library_refused_read:%'")
                    .bind(1, std::string(version))
                    .run();
            })
            .get();
    };
    refuse("0.0.1");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);

    refuse(CAMEL_VERSION_STRING); // this version has read it already
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 0);
}

// A newer version may estimate the length of an MP3 without a header better, such as without the tag before its first
// frame, so a complete scan estimates it again once per version.
TEST_F(LibraryScannerTest, AnEstimatedMp3LengthIsEstimatedAgainOncePerVersion) {
    using namespace camel::audio::testaudio;
    testutil::writeMp3(dir / "music" / "album" / "plain.mp3", makeSignal({"short", 44100, 16, 2, 3.0}), 44100, 16, 2, false);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto length = [&] { return count(store, "SELECT total_frames FROM tracks WHERE length_estimated=1"); };
    const auto estimate = length();
    ASSERT_GT(estimate, 0);
    const auto overestimate = [&](const char* version) {
        store
            .write([&](sqlite::Database& db) {
                db.exec("UPDATE tracks SET total_frames=total_frames+50000");
                db.prepare("UPDATE app_state SET value=? WHERE key LIKE 'library_refused_read:%'")
                    .bind(1, std::string(version))
                    .run();
            })
            .get();
    };
    overestimate("0.0.1");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(length(), estimate);

    overestimate(CAMEL_VERSION_STRING); // this version has estimated it already
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(length(), estimate + 50000);
}

#if defined(_WIN32)
// The once-per-version reading ends only with a complete scan; a scan after an interrupted one reads only what this
// version has not read yet.
TEST_F(LibraryScannerTest, AnInterruptedReadingAgainGoesOnWhereItStopped) {
    using namespace camel::audio::testaudio;
    const auto album = dir / "music" / "album";
    const auto pcm = makeSignal({"short", 44100, 16, 2, 3.0});
    testutil::writeMp3(album / "read.mp3", pcm, 44100, 16, 2, false);
    testutil::writeMp3(album / "left.mp3", pcm, 44100, 16, 2, false);
    testutil::writeMp3(album / "info.mp3", pcm, 44100, 16, 2, true);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto length = [&](const std::string& name) {
        return count(
            store,
            ("SELECT total_frames FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.path LIKE '%" + name + "'").c_str());
    };
    const auto estimate = length("read.mp3");
    ASSERT_GT(estimate, 0);
    const auto overestimate = [&] {
        store.write([](sqlite::Database& db) { db.exec("UPDATE tracks SET total_frames=total_frames+50000"); }).get();
    };
    store
        .write(
            [](sqlite::Database& db) { db.exec("UPDATE app_state SET value='0.0.1' WHERE key LIKE 'library_refused_read:%'"); })
        .get();
    overestimate();
    const auto infoSeen = [&] { return count(store, "SELECT last_seen FROM files WHERE path LIKE '%info.mp3'"); };
    const auto infoBefore = infoSeen();
    auto handle = heldFolder();
    ASSERT_TRUE(handle);
    ASSERT_FALSE(scanner.scan(root).complete);
    handle.reset();
    ASSERT_EQ(length("read.mp3"), estimate);
    ASSERT_EQ(length("left.mp3"), estimate);
    EXPECT_GT(infoSeen(), infoBefore); // its declared length checked by its first frame
    // As if the interrupted scan had read only the first of them.
    store.write([](sqlite::Database& db) { db.exec("UPDATE files SET last_seen=last_seen-1 WHERE path LIKE '%left.mp3'"); })
        .get();
    overestimate();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(length("read.mp3"), estimate + 50000); // not read again
    EXPECT_EQ(length("left.mp3"), estimate);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM app_state WHERE key LIKE 'library_refused_from:%'"), 0);
}
#endif

// An earlier version marked the estimated length of an MP3 with a VBRI header as exact, so a complete scan estimates it
// again once per version; a length its header declares stays.
TEST_F(LibraryScannerTest, AVbriLengthMarkedExactIsEstimatedAgainOncePerVersion) {
    using namespace camel::audio::testaudio;
    const auto album = dir / "music" / "album";
    const auto pcm = makeSignal({"short", 44100, 16, 2, 3.0});
    testutil::writeMp3(album / "info.mp3", pcm, 44100, 16, 2, true);
    testutil::writeMp3(dir / "plain.mp3", pcm, 44100, 16, 2, false);
    std::ifstream in(dir / "plain.mp3", std::ios::binary);
    const std::string plain((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // A VBRI frame, as Fraunhofer encoders write: no padding, 1044 bytes at 320 kbit/s and 44.1 kHz.
    std::string vbri = plain.substr(0, 4) + std::string(1044 - 4, '\0');
    vbri[2] = char(vbri[2] & ~0x02);
    vbri.replace(36, 18, "VBRI" + std::string("\0\1\0\0\0\x4b\0\0\0\0\0\0\0\x75", 14));
    std::ofstream(album / "vbri.mp3", std::ios::binary) << vbri + plain;
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto length = [&](const std::string& name) {
        return count(
            store,
            ("SELECT total_frames FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.path LIKE '%" + name + "'").c_str());
    };
    const auto estimate = length("vbri.mp3"), declared = length("info.mp3");
    EXPECT_EQ(estimate, 116 * 1152); // the frames after the VBRI frame
    store
        .write([](sqlite::Database& db) {
            db.exec("UPDATE tracks SET total_frames=total_frames+50000,length_estimated=0;"
                    "UPDATE app_state SET value='0.0.1' WHERE key LIKE 'library_refused_read:%'");
        })
        .get();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(length("vbri.mp3"), estimate);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE length_estimated=1"), 1);
    EXPECT_EQ(length("info.mp3"), declared + 50000); // not read again
}

TEST_F(LibraryScannerTest, OneChangedFileDoesNotCountEveryTrackAsALibraryChange) {
    constexpr int kFolders = 4, kFiles = 5;
    for (int folder = 0; folder < kFolders; ++folder) {
        fs::create_directories(dir / "music" / ("album" + std::to_string(folder)));
        for (int file = 0; file < kFiles; ++file)
            fs::copy_file(testutil::testFile("16-44.1k"),
                          dir / "music" / ("album" + std::to_string(folder)) / (std::to_string(file) + ".flac"));
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id IS NOT NULL"), kFolders * kFiles);
    const auto revision = count(store, "SELECT value FROM library_revision WHERE id=1");

    const auto changed = dir / "music" / "album0" / "0.flac";
    {
        TagLib::FLAC::File tags(changed.c_str());
        tags.tag()->setTitle("Retitled");
        ASSERT_TRUE(tags.save());
    }
    fs::last_write_time(changed, fs::last_write_time(changed) + std::chrono::seconds(2));
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE title='Retitled'"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id IS NOT NULL"), kFolders * kFiles);
    // A few steps for the changed track and the album rebuilds, never one per track of the root.
    EXPECT_LT(count(store, "SELECT value FROM library_revision WHERE id=1") - revision, kFiles);
}

TEST_F(LibraryScannerTest, AacMetadataUsesContainerTimingWithoutDecodingAudio) {
    using namespace camel::audio;
    using namespace camel::audio::testaudio;
    const auto path = dir / "music" / "album" / "track.m4a";
    testutil::copyFixture("aac-short.m4a", path);
    const auto expected = probeAacInfo(path);
    EXPECT_EQ(expected.totalFrames, openDecoder(path)->info().totalFrames);
    std::ifstream input(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(input)), {});
    input.close();
    const std::string marker = "mdat";
    const auto found = std::search(bytes.begin(), bytes.end(), marker.begin(), marker.end());
    ASSERT_NE(found, bytes.end());
    const auto offset = size_t(found - bytes.begin());
    ASSERT_GE(offset, 4u);
    const uint32_t size = (uint32_t(uint8_t(bytes[offset - 4])) << 24) | (uint32_t(uint8_t(bytes[offset - 3])) << 16) |
                          (uint32_t(uint8_t(bytes[offset - 2])) << 8) | uint8_t(bytes[offset - 1]);
    ASSERT_GE(size, 8u);
    ASSERT_LE(offset - 4 + size, bytes.size());
    std::fill(found + 4, found - 4 + std::ptrdiff_t(size), 0);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), std::streamsize(bytes.size()));
    output.close();
    EXPECT_EQ(probeAacInfo(path), expected);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    EXPECT_EQ(count(store, "SELECT total_frames FROM tracks"), int64_t(expected.totalFrames));
}

// macOS leaves "._" files with Finder data beside the tracks it copies to a NAS; they are not music.
TEST_F(LibraryScannerTest, AppleDoubleFilesAreNotAudio) {
    const auto track = audio();
    std::ofstream(track.parent_path() / ("._" + track.filename().string()), std::ios::binary)
        << std::string("\0\5\x16\7\0\2\0\0Mac OS X        ", 24);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(dir / "music"));
    ASSERT_TRUE(report.complete);
    EXPECT_TRUE(report.diagnostics.empty());
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
}

#if defined(_WIN32)
TEST_F(LibraryScannerTest, OfflineCancelledAndPartialScansRetainUnseenFiles) {
    const auto file = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    fs::remove(file);
    CancellationToken cancelled;
    cancelled.cancel();
    EXPECT_FALSE(scanner.scan(root, cancelled).complete);
    EXPECT_EQ(count(store), 1);
    // A folder that cannot be listed during an otherwise accessible scan; the file in it is not seen.
    fs::create_directories(dir / "music" / "held");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "held" / "blocked.flac");
    auto handle = heldFolder();
    ASSERT_TRUE(handle);
    const auto partial = scanner.scan(root);
    handle.reset();
    EXPECT_FALSE(partial.complete);
    EXPECT_EQ(count(store), 1);
    fs::rename(dir / "music", dir / "offline");
    const auto offline = scanner.scan(root);
    EXPECT_FALSE(offline.complete);
    EXPECT_FALSE(offline.online);
    EXPECT_NE(offline.rootError, 0);
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT online FROM roots WHERE removed IS NULL"), 0);
    fs::rename(dir / "offline", dir / "music");
    EXPECT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 1); // blocked.flac replaces the now-confirmed missing one
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE available=0"), 1);
}
#endif

TEST_F(LibraryScannerTest, ReadsEverySupportedContainer) {
    using namespace camel::audio::testaudio;
    audio();
    const GenSpec spec{"short", 44100, 16, 2, 0.1};
    const auto pcm = makeSignal(spec);
    const auto folder = dir / "music" / "album";
    writeWav(folder / "wave.wav", pcm, 44100, 16, 2);
    writeAiff(folder / "aiff.aiff", pcm, 44100, 16, 2);
    testutil::copyFixture("alac-short.m4a", folder / "alac.m4a");
    testutil::copyFixture("ape-short.ape", folder / "monkey.ape");
    testutil::copyFixture("aac-short.m4a", folder / "aac.m4a");
    testutil::copyFixture("aac-short.aac", folder / "adts.aac");
    testutil::writeMp3(folder / "mp3.mp3", pcm, 44100, 16, 2, true);
    writeAdpcm(folder / "adpcm.wav", pcm, 44100, 2, false);
    const auto raw = dsdfixture::rawDsd(4096, 2);
    dsdfixture::writeFile(folder / "dsf.dsf", dsdfixture::dsf(raw, {}));
    dsdfixture::writeFile(folder / "dff.dff", dsdfixture::dff(raw, 2, dsdfixture::kDsd64, false));
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(dir / "music"));
    for (const auto& diagnostic : report.diagnostics) ADD_FAILURE() << diagnostic;
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.updated, 11);
    EXPECT_EQ(count(store, "SELECT COUNT(DISTINCT format) FROM tracks"), 9);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE format='ape' AND bits_per_sample=16 AND total_frames=4410"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE format='adpcm' AND bits_per_sample=16"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE format='dsd' AND sample_rate=2822400 "
                           "AND bits_per_sample=1 AND total_frames=32768"),
              2);
    EXPECT_EQ(scanner.scan(scanner.addRoot(dir / "music")).updated, 0);
}

TEST_F(LibraryScannerTest, AnApeAnEarlierVersionPassedOverIsFoundInAnUnchangedFolder) {
    audio();
    testutil::copyFixture("ape-short.ape", dir / "music" / "album" / "monkey.ape");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_EQ(scanner.scan(root).updated, 2);
    store
        .write([](sqlite::Database& db) {
            db.exec("DELETE FROM tracks WHERE format='ape';DELETE FROM files WHERE path LIKE '%monkey.ape'");
        })
        .get();
    EXPECT_EQ(scanner.scan(root).updated, 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE format='ape'"), 1);
}

TEST_F(LibraryScannerTest, CancellationAfterAPublishedBatchRetainsUnseenFiles) {
    const auto file = audio();
    const auto opener = camel::audio::decoderOpener();
    auto restore = wil::scope_exit([&] { camel::audio::setDecoderOpenerForTest(opener); });
    CancellationToken token;
    camel::audio::setDecoderOpenerForTest([&, opener](const fs::path& path, camel::audio::AudioFormat format) {
        if (path.filename() == "slow.wav") waitFor([&] { return token.cancelled(); });
        return opener(path, format);
    });
    LibraryStore store(dir / "db");
    store.setScanSpeed(camel::ScanSpeed::High);
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    fs::remove(file);
    for (int folder = 0; folder < 60; folder++) {
        const auto path = dir / "music" / std::to_string(folder);
        fs::create_directories(path);
        for (int i = 0; i < 25; i++) std::ofstream(path / (std::to_string(i) + ".lrc")) << "words";
    }
    using namespace camel::audio::testaudio;
    writeWav(dir / "music" / "slow.wav", makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
    auto job = std::async(std::launch::async, [&] { return scanner.scan(root, token); });
    ASSERT_TRUE(waitFor([&] { return count(store) >= 501; }));
    token.cancel();
    const auto report = job.get();
    EXPECT_FALSE(report.complete);
    EXPECT_GE(report.seen, 500);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE kind='audio' AND available=1"), 1);
    EXPECT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 1501);
}

TEST_F(LibraryScannerTest, SlowDirectoryDoesNotBlockCompletedWorkers) {
    auto decoder = camel::audio::openDecoder(testutil::testFile("16-44.1k"));
    const auto opener = camel::audio::decoderOpener();
    auto restore = wil::scope_exit([&] { camel::audio::setDecoderOpenerForTest(opener); });
    std::promise<void> release, started;
    auto gate = release.get_future().share();
    camel::audio::setDecoderOpenerForTest([&, opener](const fs::path& path, camel::audio::AudioFormat format) {
        if (path.filename() == "slow.wav") {
            started.set_value();
            gate.wait();
        }
        return opener(path, format);
    });
    fs::create_directory(dir / "music" / "00-slow");
    using namespace camel::audio::testaudio;
    writeWav(dir / "music" / "00-slow" / "slow.wav", makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
    fs::create_directory(dir / "music" / "01-fast");
    for (int i = 0; i < 500; i++) std::ofstream(dir / "music" / "01-fast" / (std::to_string(i) + ".lrc")) << "words";
    LibraryStore store(dir / "db");
    store.setScanSpeed(camel::ScanSpeed::High); // several workers, which the default Low would not give
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    auto job = std::async(std::launch::async, [&] { return scanner.scan(root); });
    bool released = false;
    auto unblock = wil::scope_exit([&] {
        if (!released) release.set_value();
    });
    EXPECT_EQ(started.get_future().wait_for(std::chrono::seconds(8)), std::future_status::ready);
    EXPECT_TRUE(waitFor([&] { return count(store) == 500; }));
    release.set_value();
    released = true;
    EXPECT_TRUE(job.get().complete);
    EXPECT_EQ(count(store), 501);
}

TEST_F(LibraryScannerTest, SlowFileDoesNotBlockPublishingOtherFilesInTheSameDirectory) {
    using namespace camel::audio;
    using namespace camel::audio::testaudio;
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::promise<void> started, release;
    const auto gate = release.get_future().share();
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        if (path.filename() == "slow.wav") {
            started.set_value();
            gate.wait();
        }
        return original(path, format);
    });
    const auto folder = dir / "music" / "album";
    writeWav(folder / "slow.wav", makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
    for (int i = 0; i < 600; ++i) std::ofstream(folder / (std::to_string(i) + ".lrc")) << "lyrics";
    LibraryStore store(dir / "db");
    store.setScanSpeed(camel::ScanSpeed::High);
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    auto job = std::async(std::launch::async, [&] { return scanner.scan(root); });
    bool released = false;
    auto unblock = wil::scope_exit([&] {
        if (!released) release.set_value();
    });
    EXPECT_EQ(started.get_future().wait_for(std::chrono::seconds(30)), std::future_status::ready);
    EXPECT_TRUE(waitFor([&] { return count(store) >= 500; }));
    release.set_value();
    released = true;
    EXPECT_TRUE(job.get().complete);
    EXPECT_EQ(count(store), 601);
}

TEST_F(LibraryScannerTest, FingerprintsDeferDuringAScanAndResumeAfterItFinishes) {
    using namespace camel::audio;
    using namespace camel::audio::testaudio;
    const auto folder = dir / "music" / "album";
    std::ofstream(folder / "words.lrc") << "lyrics";
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::promise<void> started, release;
    const auto gate = release.get_future().share();
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        started.set_value();
        gate.wait();
        return original(path, format);
    });
    writeWav(folder / "slow.wav", makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
    auto job = std::async(std::launch::async, [&] { return scanner.scan(root); });
    bool released = false;
    auto unblock = wil::scope_exit([&] {
        if (!released) release.set_value();
    });
    EXPECT_EQ(started.get_future().wait_for(std::chrono::seconds(8)), std::future_status::ready);
    const auto deferred = scanner.fingerprint(root);
    EXPECT_FALSE(deferred.complete);
    EXPECT_EQ(deferred.hashed, 0);
    release.set_value();
    released = true;
    ASSERT_TRUE(job.get().complete);
    EXPECT_TRUE(scanner.fingerprint(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE content_hash IS NOT NULL"), 2);
}

TEST_F(LibraryScannerTest, UnchangedPendingFilesReuseTheirRecordedFingerprint) {
    std::ofstream(dir / "music" / "album" / "words.lrc") << "lyrics";
    bool playing = false;
    LibraryStore store(dir / "db");
    // Playback ahead on the same storage: one worker, no fingerprints.
    LibraryScanner scanner(store, {},
                           [&] { return playing ? PlaybackReads{{dir / "music" / "playing.flac"}, true} : PlaybackReads{}; });
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE content_hash IS NOT NULL"), 1);
    store.write([](sqlite::Database& db) { db.exec("UPDATE files SET identity_state=1"); }).get();
    playing = true;
    const auto report = scanner.scan(root);
    EXPECT_TRUE(report.complete);
    EXPECT_TRUE(report.deferred.empty());
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE content_hash IS NOT NULL AND identity_state=0"), 1);
}

// The loudness measured from a file's audio stays when its tags are read again with the file as it was, as Rebuild
// library does, and goes when the file changed, as its waveform does.
TEST_F(LibraryScannerTest, ReadingTagsAgainKeepsTheLoudnessOfAnUnchangedFile) {
    const auto file = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto analyzed = [&] { return count(store, "SELECT COUNT(*) FROM tracks WHERE rg_analysis_gain=-7.5"); };
    store.write([](sqlite::Database& db) { db.exec("UPDATE tracks SET rg_analysis_gain=-7.5,rg_analysis_peak=0.9"); }).get();
    ASSERT_EQ(analyzed(), 1);
    requestMetadataReread(store);
    const auto reread = scanner.scan(root);
    ASSERT_TRUE(reread.complete);
    ASSERT_EQ(reread.updated, 1U) << "its tags were read again";
    EXPECT_EQ(analyzed(), 1) << "the file is as it was";
    std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::seconds(10));
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(analyzed(), 0) << "the file changed";
}

TEST_F(LibraryScannerTest, ReparseDirectoriesDoNotEscapeOrLoop) {
    audio();
    fs::create_directories(dir / "outside");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "outside" / "outside.flac");
#if defined(_WIN32)
    // Junctions do not require the symbolic-link privilege.
    const auto junction = [&](const fs::path& link, const fs::path& target) {
        const auto command = L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >nul";
        return _wsystem(command.c_str()) == 0;
    };
#else
    const auto junction = [&](const fs::path& link, const fs::path& target) {
        std::error_code error;
        fs::create_directory_symlink(target, link, error);
        return !error;
    };
#endif
    auto removeLinks = wil::scope_exit([&] {
        std::error_code error;
        fs::remove(dir / "music" / "escape", error);
        fs::remove(dir / "music" / "album" / "cycle", error);
        fs::remove(dir / "music", error);
    });
    ASSERT_TRUE(junction(dir / "music" / "escape", dir / "outside"));
    ASSERT_TRUE(junction(dir / "music" / "album" / "cycle", dir / "music"));
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    EXPECT_EQ(scanner.addRoot(dir / "music" / "album" / "cycle"), root);
    const auto report = scanner.scan(root);
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.linksPassedOver, 2u) << "told, so that a log shows why their files are not in the library";
    EXPECT_EQ(count(store), 1);
    fs::remove(dir / "music" / "escape");
    fs::remove(dir / "music" / "album" / "cycle");
    fs::rename(dir / "music", dir / "original");
    ASSERT_TRUE(junction(dir / "music", dir / "outside"));
    EXPECT_FALSE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
}

#if defined(_WIN32)
// A cloud sync client's placeholder (OneDrive, Synology Drive) is a reparse point that is the file or folder itself, not
// a link to another path. Windows hides it from programs on the computer that holds it, but a share shows it as one: a
// reporter's library folder on a share lost its 43 placeholders, passed over as links.
TEST_F(LibraryScannerTest, CloudPlaceholdersOnAShareAreScannedAsTheFilesAndFoldersTheyAre) {
    const auto cloud = dir / "cloud";
    const fs::path share = L"\\\\localhost\\C$" + cloud.wstring().substr(2);
    if (cloud.wstring().substr(1, 2) != L":\\" || !fs::exists(share.parent_path()))
        GTEST_SKIP() << "the test folder is not reachable through this computer's C$ share";
    fs::create_directories(cloud / "music" / "album");
    fs::copy_file(testutil::testFile("16-44.1k"), cloud / "music" / "album" / "placeholder.flac");
    CF_SYNC_REGISTRATION registration{sizeof(registration)};
    registration.ProviderName = L"CamelPlayer tests";
    registration.ProviderVersion = L"1";
    registration.ProviderId = {0x6b1e3c52, 0x0d4f, 0x4a8e, {0x9c, 0x31, 0x5e, 0x27, 0x8a, 0x40, 0x11, 0xd3}};
    CF_SYNC_POLICIES policies{sizeof(policies)};
    policies.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    policies.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    ASSERT_EQ(CfRegisterSyncRoot(cloud.c_str(), &registration, &policies, CF_REGISTER_FLAG_NONE), S_OK);
    auto unregister = wil::scope_exit([&] { CfUnregisterSyncRoot(cloud.c_str()); });
    for (const auto& path : {cloud / "music", cloud / "music" / "album", cloud / "music" / "album" / "placeholder.flac"}) {
        wil::unique_handle handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                              FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        ASSERT_TRUE(handle) << path.string();
        const std::string identity = path.filename().string();
        ASSERT_EQ(CfConvertToPlaceholder(handle.get(), identity.data(), DWORD(identity.size()), CF_CONVERT_FLAG_MARK_IN_SYNC,
                                         nullptr, nullptr),
                  S_OK)
            << path.string();
    }
    WIN32_FIND_DATAW found{};
    wil::unique_hfind find(FindFirstFileExW((share / "music" / "album" / "placeholder.flac").c_str(), FindExInfoBasic, &found,
                                            FindExSearchNameMatch, nullptr, 0));
    ASSERT_TRUE(find);
    ASSERT_TRUE(found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) << "the share shows the placeholder as one";
    EXPECT_EQ(found.dwReserved0 & 0xFFFF0FFF, 0x9000001AU) << "IO_REPARSE_TAG_CLOUD_n, as the reporter's 0x9000201A";

    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(share / "music"));
    EXPECT_TRUE(report.complete) << (report.diagnostics.empty() ? "" : report.diagnostics.front());
    EXPECT_EQ(report.linksPassedOver, 0u);
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
}

// A cloud sync client's placeholder whose data is online only is passed over: reading its tags would make the client
// download it, and a scan would download a whole library kept in the cloud. One kept on this computer is scanned as the
// file it is (CR3-R05-02).
TEST_F(LibraryScannerTest, AnOnlineOnlyCloudPlaceholderIsPassedOverUnread) {
    const auto cloud = dir / "cloud";
    fs::create_directories(cloud / "music" / "album");
    fs::copy_file(testutil::testFile("16-44.1k"), cloud / "music" / "album" / "online.flac");
    fs::copy_file(testutil::testFile("16-44.1k"), cloud / "music" / "album" / "kept.flac");
    CF_SYNC_REGISTRATION registration{sizeof(registration)};
    registration.ProviderName = L"CamelPlayer tests";
    registration.ProviderVersion = L"1";
    registration.ProviderId = {0x6b1e3c52, 0x0d4f, 0x4a8e, {0x9c, 0x31, 0x5e, 0x27, 0x8a, 0x40, 0x11, 0xd3}};
    CF_SYNC_POLICIES policies{sizeof(policies)};
    policies.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    policies.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    ASSERT_EQ(CfRegisterSyncRoot(cloud.c_str(), &registration, &policies, CF_REGISTER_FLAG_NONE), S_OK);
    auto unregister = wil::scope_exit([&] { CfUnregisterSyncRoot(cloud.c_str()); });
    const auto online = cloud / "music" / "album" / "online.flac";
    for (const auto& path : {cloud / "music", cloud / "music" / "album", online, cloud / "music" / "album" / "kept.flac"}) {
        wil::unique_handle handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                              FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        ASSERT_TRUE(handle) << path.string();
        const std::string identity = path.filename().string();
        ASSERT_EQ(CfConvertToPlaceholder(handle.get(), identity.data(), DWORD(identity.size()), CF_CONVERT_FLAG_MARK_IN_SYNC,
                                         nullptr, nullptr),
                  S_OK)
            << path.string();
    }
    {
        // Dehydrating needs the provider connected; it leaves before the scan, as a client that is not running.
        const CF_CALLBACK_REGISTRATION none[] = {CF_CALLBACK_REGISTRATION_END};
        CF_CONNECTION_KEY connection{};
        ASSERT_EQ(CfConnectSyncRoot(cloud.c_str(), none, nullptr, CF_CONNECT_FLAG_NONE, &connection), S_OK);
        auto disconnect = wil::scope_exit([&] { CfDisconnectSyncRoot(connection); });
        wil::unique_handle handle(
            CreateFileW(online.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        ASSERT_TRUE(handle);
        LARGE_INTEGER whole{};
        whole.QuadPart = -1;
        ASSERT_EQ(CfDehydratePlaceholder(handle.get(), {}, whole, CF_DEHYDRATE_FLAG_NONE, nullptr), S_OK);
    }
    const auto onlineOnly = [&] { return (GetFileAttributesW(online.c_str()) & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0; };
    ASSERT_TRUE(onlineOnly()) << "the placeholder's data is in the cloud";

    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto report = scanner.scan(scanner.addRoot(cloud / "music"));
    EXPECT_TRUE(report.complete) << (report.diagnostics.empty() ? "" : report.diagnostics.front());
    EXPECT_TRUE(report.diagnostics.empty()) << report.diagnostics.front();
    EXPECT_EQ(count(store), 1) << "the file kept on this computer alone";
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 1);
    EXPECT_TRUE(onlineOnly()) << "the scan made the client fetch it";
}

// A file scanned while its data was here, then left online only by the sync client ("Free up space"), stays in the
// library as it was: passed over unread, not taken for missing and deleted 30 days later with its plays (CR3-R06-01).
TEST_F(LibraryScannerTest, AFileLeftOnlineOnlyAfterItsScanStaysInTheLibrary) {
    const auto cloud = dir / "cloud";
    fs::create_directories(cloud / "music" / "album");
    const auto freed = cloud / "music" / "album" / "freed.flac";
    fs::copy_file(testutil::testFile("16-44.1k"), freed);
    fs::copy_file(testutil::testFile("16-44.1k"), cloud / "music" / "album" / "kept.flac");
    CF_SYNC_REGISTRATION registration{sizeof(registration)};
    registration.ProviderName = L"CamelPlayer tests";
    registration.ProviderVersion = L"1";
    registration.ProviderId = {0x6b1e3c52, 0x0d4f, 0x4a8e, {0x9c, 0x31, 0x5e, 0x27, 0x8a, 0x40, 0x11, 0xd3}};
    CF_SYNC_POLICIES policies{sizeof(policies)};
    policies.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    policies.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    ASSERT_EQ(CfRegisterSyncRoot(cloud.c_str(), &registration, &policies, CF_REGISTER_FLAG_NONE), S_OK);
    auto unregister = wil::scope_exit([&] { CfUnregisterSyncRoot(cloud.c_str()); });
    for (const auto& path : {cloud / "music", cloud / "music" / "album", freed, cloud / "music" / "album" / "kept.flac"}) {
        wil::unique_handle handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                              FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        ASSERT_TRUE(handle) << path.string();
        const std::string identity = path.filename().string();
        ASSERT_EQ(CfConvertToPlaceholder(handle.get(), identity.data(), DWORD(identity.size()), CF_CONVERT_FLAG_MARK_IN_SYNC,
                                         nullptr, nullptr),
                  S_OK)
            << path.string();
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(cloud / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 2);
    {
        const CF_CALLBACK_REGISTRATION none[] = {CF_CALLBACK_REGISTRATION_END};
        CF_CONNECTION_KEY connection{};
        ASSERT_EQ(CfConnectSyncRoot(cloud.c_str(), none, nullptr, CF_CONNECT_FLAG_NONE, &connection), S_OK);
        auto disconnect = wil::scope_exit([&] { CfDisconnectSyncRoot(connection); });
        wil::unique_handle handle(
            CreateFileW(freed.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        ASSERT_TRUE(handle);
        LARGE_INTEGER whole{};
        whole.QuadPart = -1;
        ASSERT_EQ(CfDehydratePlaceholder(handle.get(), {}, whole, CF_DEHYDRATE_FLAG_NONE, nullptr), S_OK);
    }
    ASSERT_TRUE(GetFileAttributesW(freed.c_str()) & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS);

    const auto again = scanner.scan(root);
    EXPECT_TRUE(again.complete);
    EXPECT_EQ(again.onlineOnlyPassedOver, 1U);
    EXPECT_EQ(count(store), 2) << "the freed file is still there, only its data is in the cloud";
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE missing_since IS NOT NULL"), 0);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks"), 2);
    EXPECT_TRUE(GetFileAttributesW(freed.c_str()) & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) << "the scan fetched it";
}
#endif

TEST_F(LibraryScannerTest, MonitorScansChangesAndReconnectsAnOfflineRoot) {
    const auto renameWhenReleased = [&](const fs::path& from, const fs::path& to) {
        return waitFor([&] {
            std::error_code error;
            fs::rename(from, to, error);
            return !error;
        });
    };
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(100);
    options.coalesce = std::chrono::milliseconds(100);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    audio("two.flac");
    ASSERT_TRUE(waitFor([&] { return count(store) == 2; }));
    fs::remove(dir / "music" / "album" / "one.flac");
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    ASSERT_TRUE(renameWhenReleased(dir / "music", dir / "offline"));
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots WHERE removed IS NULL") == 0; }));
    EXPECT_EQ(count(store), 1);
    ASSERT_TRUE(renameWhenReleased(dir / "offline", dir / "music"));
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots WHERE removed IS NULL") == 1; }));
    EXPECT_EQ(count(store), 1);
}

TEST_F(LibraryScannerTest, AStorageBackBeforeTheNextCheckIsWatchedAgain) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    std::atomic<int> checks = 0;
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::seconds(4);
    options.coalesce = std::chrono::milliseconds(100);
    options.reachable = [&](const fs::path&) {
        ++checks;
        return true;
    };
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    ASSERT_TRUE(waitFor([&] { return checks >= 2; }));
    fs::rename(dir / "music", dir / "away");
    EXPECT_FALSE(scanner.scan(root).online);
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots") == 0; }));
    fs::rename(dir / "away", dir / "music");
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots") == 1; }));
    audio("two.flac");
    EXPECT_TRUE(waitFor([&] { return count(store) == 2; }, std::chrono::seconds(10)));
}

TEST_F(LibraryScannerTest, AStorageAwayForAMomentIsStillWatched) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::seconds(1);
    options.coalesce = std::chrono::milliseconds(500);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    fs::rename(dir / "music", dir / "away");
    fs::rename(dir / "away", dir / "music");
    std::this_thread::sleep_for(std::chrono::seconds(3));
    audio("two.flac");
    EXPECT_TRUE(waitFor([&] { return count(store) == 2; }, std::chrono::seconds(10)));
}

TEST_F(LibraryScannerTest, AnotherMountOfItsStorageKeepsEveryRecord) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto file = count(store, "SELECT id FROM files WHERE available=1");
    store.write([](sqlite::Database& db) { db.exec("UPDATE files SET volume_serial=volume_serial+1"); }).get();
    const auto report = scanner.scan(root);
    ASSERT_TRUE(report.complete);
    EXPECT_EQ(report.updated, 0);
    EXPECT_EQ(report.moved, 0);
    EXPECT_EQ(count(store, "SELECT id FROM files"), file);
}

TEST_F(LibraryScannerTest, AnEmptyFolderWhereTheStorageWasLosesNoFile) {
    const auto file = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto key = "library_storage:" + std::to_string(root);
    const auto keep = [&](const std::string& storage) {
        std::string before;
        store
            .write([&](sqlite::Database& db) {
                auto row = db.prepare("SELECT value FROM app_state WHERE key=?");
                if (row.bind(1, key).step()) before = row.text(0);
                db.prepare("INSERT OR REPLACE INTO app_state(key,value) VALUES(?,?)").bind(1, key).bind(2, storage).run();
            })
            .get();
        return before;
    };
    const auto storage = keep("another storage");
    fs::remove(file);
    const auto report = scanner.scan(root);
    EXPECT_FALSE(report.complete);
    EXPECT_EQ(report.diagnostics.size(), 1u);
    EXPECT_EQ(count(store), 1);
    keep(storage);
    EXPECT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 0);
}

#if defined(__APPLE__)
TEST_F(LibraryScannerTest, AStorageUnmountedAndMountedAgainKeepsItsFiles) {
    testutil::MacDiskImage other(dir / "other", "APFS");
    testutil::MacDiskImage disk(dir / "disk", "APFS");
    ASSERT_TRUE(other.mounted && disk.mounted);
    fs::copy_file(testutil::testFile("16-44.1k"), disk.root / "one.flac");
    const auto volume = [&] { return library::fileVersion(disk.root / "one.flac").volume; };
    const auto before = volume();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(disk.root);
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto file = count(store, "SELECT id FROM files WHERE kind='audio' AND available=1");
    ASSERT_TRUE(disk.detach());
    EXPECT_FALSE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE kind='audio' AND available=1"), 1);
    ASSERT_TRUE(other.detach());
    ASSERT_TRUE(disk.attach());
    RecordProperty("volumeChanged", volume() != before);
    const auto report = scanner.scan(root);
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(report.updated, 0);
    EXPECT_EQ(count(store, "SELECT id FROM files WHERE kind='audio'"), file);
}

TEST_F(LibraryScannerTest, AFolderRenamedOnlyInCaseIsListedOnce) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto file = count(store, "SELECT id FROM files WHERE available=1");
    const auto music = camel::pathFromUtf8([&] {
        auto db = store.openReader();
        auto row = db.prepare("SELECT path FROM roots");
        row.step();
        return row.text(0);
    }());
    fs::rename(music / "album", music / "ALBUM");
    const auto report = scanner.scan(root, {}, {music / "ALBUM", music / "album"});
    EXPECT_TRUE(report.complete) << (report.diagnostics.empty() ? "" : report.diagnostics.front());
    EXPECT_EQ(count(store), 1);
    EXPECT_EQ(count(store, "SELECT id FROM files WHERE available=1"), file);
}

TEST_F(LibraryScannerTest, FoldersThatDifferOnlyInCaseAreToldApart) {
    const testutil::MacDiskImage disk(dir / "disk", "Case-sensitive APFS");
    ASSERT_TRUE(disk.mounted);
    for (const auto* name : {"Music", "music", "MUSIC"}) fs::create_directory(disk.root / name);
    for (const auto* name : {"Music", "music", "MUSIC"})
        EXPECT_EQ(camel::platform::spellingOnDisk(disk.root / name).filename(), name);
}
#endif

TEST_F(LibraryScannerTest, PeriodicScanRunsWithoutANotification) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(150);
    options.offlineInterval = std::chrono::milliseconds(50);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT COUNT(*) FROM roots WHERE last_scan IS NOT NULL") == 1; }));
    store.write([](sqlite::Database& db) { db.exec("UPDATE roots SET online=0"); }).get();
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots WHERE removed IS NULL") == 1; }));
}

// The owner's NAS sends no change notification for a write that keeps a file's size, as a tagger writing into a tag's
// padding makes (2026-11-18). A scan that finds such an edit after the storage was watched has it scanned every half hour
// from then on, after a restart too, instead of every six hours.
TEST_F(LibraryScannerTest, AStorageThatMissedAnEditIsScannedSooner) {
    audio("one.flac");
    audio("two.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::hours(6);
    options.missedEditsPollInterval = std::chrono::milliseconds(300);
    options.offlineInterval = std::chrono::milliseconds(50);
    options.coalesce = std::chrono::milliseconds(50);
    options.ignoreModified = true;
    const auto edit = [&](const char* name) {
        const auto file = dir / "music" / "album" / name;
        fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(10));
    };
    const auto storedTime = [&](const char* name) {
        return count(store, (std::string("SELECT mtime FROM files WHERE name='") + name + "'").c_str());
    };
    {
        LibraryMonitor monitor(store, options);
        ASSERT_TRUE(waitFor([&] { return count(store, "SELECT COUNT(*) FROM roots WHERE last_scan IS NOT NULL") == 1; }));
        const auto one = storedTime("one.flac");
        edit("one.flac");
        const auto found = [&] { return storedTime("one.flac") != one; };
        const auto scanNowFindsIt = [&] {
            monitor.scanAll();
            return waitFor(found, std::chrono::seconds(2));
        };
        ASSERT_TRUE(waitFor(scanNowFindsIt));
        const auto two = storedTime("two.flac");
        edit("two.flac");
        EXPECT_TRUE(waitFor([&] { return storedTime("two.flac") != two; }));
    }
    store.write([](sqlite::Database& db) { db.exec("UPDATE roots SET last_scan=0"); }).get();
    LibraryMonitor restarted(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT last_scan FROM roots") > 0; })); // its start's scan
    const auto two = storedTime("two.flac");
    edit("two.flac");
    EXPECT_TRUE(waitFor([&] { return storedTime("two.flac") != two; }));
}

TEST_F(LibraryScannerTest, AReachableRootIsOnlineBeforeItsScanFinishes) {
    using namespace camel::audio;
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::atomic<bool> release = false;
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return original(path, format);
    });
    fs::create_directories(dir / "music" / "album");
    testaudio::writeWav(dir / "music" / "album" / "a.wav", testaudio::makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    store.write([](sqlite::Database& db) { db.exec("UPDATE roots SET online=0"); }).get();
    LibraryMonitor::Options options;
    options.offlineInterval = std::chrono::milliseconds(50);
    LibraryMonitor monitor(store, options);
    auto finish = wil::scope_exit([&] { release = true; }); // before the monitor joins its blocked scan
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT online FROM roots WHERE removed IS NULL") == 1; }));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM roots WHERE last_scan IS NOT NULL"), 0);
}

TEST_F(LibraryScannerTest, AlbumsAppearWithEachBatchOfAFirstScan) {
    using namespace camel::audio;
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::atomic<bool> release = false;
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        while (path.filename() == L"late.wav" && !release) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return original(path, format);
    });
    const auto signal = testaudio::makeSignal({"short", 44100, 16, 2, 0.01});
    fs::create_directories(dir / "music" / "first");
    fs::create_directories(dir / "music" / "late");
    for (int i = 0; i < 500; ++i)
        testaudio::writeWav(dir / "music" / "first" / (std::to_string(i) + ".wav"), signal, 44100, 16, 2);
    testaudio::writeWav(dir / "music" / "late" / "late.wav", signal, 44100, 16, 2);
    LibraryStore store(dir / "db");
    store.setScanSpeed(camel::ScanSpeed::High); // 500 files on the one worker of Low outlast the wait under ASan
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    auto scan = std::async(std::launch::async, [&] { return scanner.scan(root); });
    auto finish = wil::scope_exit([&] { release = true; }); // before the scan future joins
    // The scan's threads run in background mode, so a busy computer can hold them for minutes; the late file holds the
    // scan until released, so the 500 before it are given that time.
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT COUNT(*) FROM albums") == 1; }, std::chrono::seconds(300)));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id IS NOT NULL"), 500);
    const auto progress = store.scanProgress();
    EXPECT_EQ(progress.scans, 1);
    EXPECT_EQ(progress.found, 501);
    EXPECT_EQ(progress.checked, 500);
    EXPECT_EQ(progress.finishing, 0);
    release = true;
    EXPECT_TRUE(scan.get().complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 2);
    EXPECT_EQ(store.scanProgress().scans, 0);
    EXPECT_EQ(store.scanProgress().found, 0);
}

TEST_F(LibraryScannerTest, AnotherRootIsAddedAndScannedWhileALongScanRuns) {
    using namespace camel::audio;
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::atomic<bool> release = false;
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        while (path.filename() == L"late.wav" && !release) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return original(path, format);
    });
    const auto signal = testaudio::makeSignal({"short", 44100, 16, 2, 0.01});
    fs::create_directories(dir / "music" / "late");
    fs::create_directories(dir / "other" / "album");
    testaudio::writeWav(dir / "music" / "late" / "late.wav", signal, 44100, 16, 2);
    testaudio::writeWav(dir / "other" / "album" / "b.wav", signal, 44100, 16, 2);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto first = scanner.addRoot(dir / "music");
    std::optional<std::future<int64_t>> add;
    auto slow = std::async(std::launch::async, [&] { return scanner.scan(first); });
    auto finish = wil::scope_exit([&] { release = true; }); // before the futures join
    ASSERT_TRUE(waitFor([&] { return store.scanProgress().found == 1; }));
    add = std::async(std::launch::async, [&] { return scanner.addRoot(dir / "other"); });
    ASSERT_EQ(add->wait_for(std::chrono::seconds(10)), std::future_status::ready);
    const auto second = add->get();
    EXPECT_TRUE(scanner.scan(second).complete); // while the first root's scan still waits
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM roots WHERE last_scan IS NOT NULL"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 1);
    release = true;
    EXPECT_TRUE(slow.get().complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 2);
}

TEST_F(LibraryScannerTest, AnUnchangedTrackWithoutAnAlbumIsGroupedByTheNextScan) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    store.write([](sqlite::Database& db) { db.exec("UPDATE tracks SET album_id=NULL; DELETE FROM albums;"); }).get();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 1);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id IS NOT NULL"), 1);
}

TEST_F(LibraryScannerTest, PlaybackReducesDirectoryWorkersAndPauseRestoresConcurrency) {
    using namespace camel::audio;
    openDecoder(testutil::testFile("16-44.1k"));
    const auto original = decoderOpener();
    auto restore = wil::scope_exit([&] { setDecoderOpenerForTest(original); });
    std::atomic<int> active = 0, maximum = 0;
    setDecoderOpenerForTest([&](const fs::path& path, AudioFormat format) {
        const auto workers = ++active;
        auto done = wil::scope_exit([&] { --active; });
        int previous = maximum.load();
        while (workers > previous && !maximum.compare_exchange_weak(previous, workers)) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(75));
        return original(path, format);
    });
    bool playing = true;
    LibraryStore store(dir / "db");
    store.setScanSpeed(camel::ScanSpeed::High); // the paused passes take more than the one worker of Low
    // Playback ahead on the same storage: one worker, no fingerprints.
    LibraryScanner scanner(store, {},
                           [&] { return playing ? PlaybackReads{{dir / "music" / "playing.flac"}, true} : PlaybackReads{}; });
    const auto root = scanner.addRoot(dir / "music");
    for (int pass = 0; pass < 2; ++pass) {
        for (int album = 0; album < 4; ++album) {
            const auto folder = dir / "music" / std::to_string(album);
            fs::create_directories(folder);
            using namespace camel::audio::testaudio;
            writeWav(folder / (std::to_string(pass) + ".wav"), makeSignal({"short", 44100, 16, 2, 0.1}), 44100, 16, 2);
        }
        maximum = 0;
        ASSERT_TRUE(scanner.scan(root).complete);
        if (playing)
            EXPECT_EQ(maximum.load(), 1);
        else
            EXPECT_GT(maximum.load(), 1);
        EXPECT_LE(maximum.load(), 4);
        playing = false;
    }
}

TEST_F(LibraryScannerTest, AttributeNotificationTriggersAnIncrementalScan) {
    const auto file = audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(100);
    options.coalesce = std::chrono::milliseconds(100);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    store.write([](sqlite::Database& db) { db.exec("UPDATE files SET name=NULL"); }).get(); // what a scan fills in
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(file.c_str());
    auto restore = wil::scope_exit([&] { SetFileAttributesW(file.c_str(), attributes); });
    ASSERT_TRUE(SetFileAttributesW(file.c_str(), attributes | FILE_ATTRIBUTE_HIDDEN));
#else
    struct stat info{};
    ASSERT_EQ(stat(file.c_str(), &info), 0);
    auto restore = wil::scope_exit([&] { chflags(file.c_str(), info.st_flags); });
    ASSERT_EQ(chflags(file.c_str(), info.st_flags | UF_HIDDEN), 0);
#endif
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT COUNT(*) FROM files WHERE name IS NULL") == 0; }));
    EXPECT_EQ(count(store), 1);
}

} // namespace

TEST_F(LibraryScannerTest, AScanOfAnUnchangedLibraryWritesNoFileOrFolder) {
    for (int i = 0; i < 20; ++i) {
        fs::create_directories(dir / "music" / std::to_string(i));
        std::ofstream(dir / "music" / std::to_string(i) / "words.lrc") << "lyrics";
    }
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store), 20);
    const auto rowsWritten = [&] {
        int64_t rows = 0;
        store.write([&](sqlite::Database& db) { rows = db.scalar("SELECT total_changes()").value(); }).get();
        return rows;
    };
    const auto before = rowsWritten();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_LE(rowsWritten() - before, 8); // the root's own rows, far from one for each of the 40
    EXPECT_EQ(count(store), 20);
    fs::remove(dir / "music" / "7" / "words.lrc");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store), 19);
}

// An album is added when a scan first puts its files into the library, not when they were made on the disk: one copied
// in later, with the old times a copy can keep, is recently added before one scanned earlier.
TEST_F(LibraryScannerTest, AnAlbumIsAddedWhenAScanFirstFindsIt) {
    fs::create_directories(dir / "music" / "earlier");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "earlier" / "one.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto first = browseAlbums(store, AlbumSort::Added, std::nullopt, 0, 10, std::nullopt, {});
    ASSERT_EQ(first.albums.size(), 1u);
    const int64_t earlier = first.albums.front().id;

    std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // added times count seconds
    fs::create_directories(dir / "music" / "later");
    const auto later = dir / "music" / "later" / "one.flac";
    fs::copy_file(testutil::testFile("16-44.1k"), later);
#if defined(_WIN32)
    {
        const wil::unique_hfile file(CreateFileW(later.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                                 FILE_ATTRIBUTE_NORMAL, nullptr));
        ASSERT_TRUE(file);
        SYSTEMTIME made{2001, 1, 1, 1};
        FILETIME old{};
        ASSERT_TRUE(SystemTimeToFileTime(&made, &old));
        ASSERT_TRUE(SetFileTime(file.get(), &old, nullptr, &old));
    }
#else
    fs::last_write_time(later, fs::last_write_time(later) - std::chrono::hours(24 * 365 * 25));
#endif
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto second = browseAlbums(store, AlbumSort::Added, std::nullopt, 0, 10, std::nullopt, {});
    ASSERT_EQ(second.albums.size(), 2u);
    EXPECT_NE(second.albums.front().id, earlier) << "the album scanned in later is the most recently added";

    // A file changed on the disk is read in again, and its album is added again.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
#if defined(_WIN32)
    {
        const auto changed = dir / "music" / "earlier" / "one.flac";
        const wil::unique_hfile file(CreateFileW(changed.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                                 FILE_ATTRIBUTE_NORMAL, nullptr));
        ASSERT_TRUE(file);
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        ASSERT_TRUE(SetFileTime(file.get(), nullptr, nullptr, &now));
    }
#else
    fs::last_write_time(dir / "music" / "earlier" / "one.flac", fs::file_time_type::clock::now());
#endif
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto third = browseAlbums(store, AlbumSort::Added, std::nullopt, 0, 10, std::nullopt, {});
    ASSERT_EQ(third.albums.size(), 2u);
    EXPECT_EQ(third.albums.front().id, earlier) << "the album whose file changed is the most recently added";
}

TEST_F(LibraryScannerTest, AFolderScanReconcilesOnlyThatSubtree) {
    audio();
    fs::create_directories(dir / "music" / "other");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "other" / "x.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto scanned = count(store, "SELECT last_scan FROM roots");
    auto reader = store.openReader();
    auto row = reader.prepare("SELECT path FROM roots");
    ASSERT_TRUE(row.step());
    const fs::path stored = camel::pathFromUtf8(row.text(0));

    audio("two.flac");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "other" / "y.flac");
    fs::remove(dir / "music" / "other" / "x.flac");
    ASSERT_TRUE(scanner.scan(root, {}, {stored / "album"}).complete);
    EXPECT_EQ(count(store), 3); // one, two, and x still listed: "other" was not scanned
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE path LIKE '%y.flac'"), 0);
    EXPECT_EQ(count(store, "SELECT last_scan FROM roots"), scanned);

    ASSERT_TRUE(scanner.scan(root, {}, {stored / "other"}).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE available=1 AND path LIKE '%x.flac'"), 0);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM files WHERE available=1 AND path LIKE '%y.flac'"), 1);

    fs::remove_all(dir / "music" / "album");
    ASSERT_TRUE(scanner.scan(root, {}, {stored / "album"}).complete);
    EXPECT_EQ(count(store), 1);
}

namespace {

#if defined(_WIN32)
// Denies the current user `access` to `path` until it goes out of scope.
class Denied {
public:
    Denied(fs::path path, DWORD access) : path_(std::move(path)) {
        PACL dacl = nullptr;
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (GetNamedSecurityInfoW(path_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr,
                                  &descriptor) != ERROR_SUCCESS)
            throw std::runtime_error("cannot read the folder's permissions");
        descriptor_.reset(descriptor);
        dacl_ = dacl;
        EXPLICIT_ACCESS_W deny{};
        deny.grfAccessPermissions = access;
        deny.grfAccessMode = DENY_ACCESS;
        deny.grfInheritance = NO_INHERITANCE;
        BuildTrusteeWithNameW(&deny.Trustee, const_cast<wchar_t*>(L"CURRENT_USER"));
        PACL denying = nullptr;
        if (SetEntriesInAclW(1, &deny, dacl, &denying) != ERROR_SUCCESS) throw std::runtime_error("cannot build the deny entry");
        const wil::unique_hlocal freed(denying);
        if (SetNamedSecurityInfoW(const_cast<wchar_t*>(path_.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                  nullptr, denying, nullptr) != ERROR_SUCCESS)
            throw std::runtime_error("cannot deny the folder");
    }
    ~Denied() {
        SetNamedSecurityInfoW(const_cast<wchar_t*>(path_.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              dacl_, nullptr);
    }
    Denied(const Denied&) = delete;
    Denied& operator=(const Denied&) = delete;

private:
    fs::path path_;
    wil::unique_hlocal_security_descriptor descriptor_;
    PACL dacl_ = nullptr; // within descriptor_
};
#else
constexpr fs::perms FILE_LIST_DIRECTORY = fs::perms::owner_read;

class Denied {
public:
    Denied(fs::path path, fs::perms access) : path_(std::move(path)), kept_(fs::status(path_).permissions()) {
        fs::permissions(path_, access, fs::perm_options::remove);
    }
    ~Denied() { fs::permissions(path_, kept_); }
    Denied(const Denied&) = delete;
    Denied& operator=(const Denied&) = delete;

private:
    fs::path path_;
    fs::perms kept_;
};
#endif

} // namespace

// The data folder walked at start after Reset everything, and for its size in Settings: an entry that cannot be read
// or removed ends neither walk, which ran before the log and the crash dumps were set up, or off the UI thread.
TEST(FolderWalk, AnEntryThatCannotBeReadOrRemovedIsPassedOver) {
    const auto root = testutil::tempDir() / "folder-walk";
    fs::remove_all(root);
    fs::create_directories(root / "locked");
    std::ofstream(root / "a.bin", std::ios::binary) << std::string(100, 'x');
    std::ofstream(root / "locked" / "b.bin", std::ios::binary) << std::string(50, 'y');
    {
        const Denied listing(root / "locked", FILE_LIST_DIRECTORY);
        uintmax_t size = 0;
        EXPECT_NO_THROW(size = camel::sizeOnDisk(root));
        EXPECT_EQ(size, 100u);
    }
    EXPECT_EQ(camel::sizeOnDisk(root), 150u);
    std::ofstream(root / "held.bin", std::ios::binary) << 'z';
#if defined(_WIN32)
    const wil::unique_hfile held(
        CreateFileW((root / "held.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
#else
    ASSERT_EQ(chflags((root / "held.bin").c_str(), UF_IMMUTABLE), 0);
    const auto held = wil::scope_exit([&] { chflags((root / "held.bin").c_str(), 0); });
#endif
    std::vector<fs::path> kept;
    EXPECT_NO_THROW(kept = camel::removeEntries(root));
    EXPECT_EQ(kept, std::vector<fs::path>{L"held.bin"});
    EXPECT_FALSE(fs::exists(root / "a.bin"));
    EXPECT_FALSE(fs::exists(root / "locked"));
}

// A folder that cannot be checked, as when a share blinks or a folder is being renamed, is not a folder that is gone: its
// files stay as they are, and the scan is left to be done again.
TEST_F(LibraryScannerTest, AFolderThatCannotBeCheckedKeepsItsFiles) {
    const auto disc = dir / "music" / "album" / "disc";
    fs::create_directories(disc);
    fs::copy_file(testutil::testFile("16-44.1k"), disc / "one.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store), 1);
    auto reader = store.openReader();
    auto row = reader.prepare("SELECT path FROM roots");
    ASSERT_TRUE(row.step());
    const fs::path stored = camel::pathFromUtf8(row.text(0));
    {
#if defined(_WIN32)
        const Denied listing(dir / "music" / "album", FILE_LIST_DIRECTORY);
        const Denied attributes(disc, FILE_READ_ATTRIBUTES);
        ASSERT_EQ(GetFileAttributesW(disc.c_str()), INVALID_FILE_ATTRIBUTES);
        ASSERT_EQ(GetLastError(), DWORD(ERROR_ACCESS_DENIED));
#else
        const Denied listing(dir / "music" / "album", fs::perms::owner_all);
        std::error_code error;
        ASSERT_FALSE(fs::exists(disc, error));
        ASSERT_EQ(error, std::errc::permission_denied);
#endif
        const auto report = scanner.scan(root, {}, {stored / "album" / "disc"});
        EXPECT_FALSE(report.complete);
        EXPECT_EQ(report.deferred, std::vector<fs::path>{stored / "album" / "disc"}) << "the monitor scans it again";
    }
    EXPECT_EQ(count(store), 1);
}

// A library folder's name as it reads on disk is kept for while it is away, so a scan that cannot reach it keeps it too.
TEST_F(LibraryScannerTest, AScanOfAFolderThatIsAwayKeepsItsName) {
    const auto music = dir / "My Music";
    fs::create_directories(music);
    fs::copy_file(testutil::testFile("16-44.1k"), music / "one.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(music);
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto shown = [&] {
        auto reader = store.openReader();
        auto row = reader.prepare("SELECT display,location FROM roots");
        row.step();
        return std::pair{row.text(0), row.text(1)};
    };
    const auto before = shown();
    ASSERT_TRUE(before.first.ends_with("My Music")) << before.first;
    fs::rename(music, dir / "away");
    EXPECT_FALSE(scanner.scan(root).online);
    EXPECT_EQ(shown(), before);
}

// A folder this user may not list, as System Volume Information under a drive added whole or a NAS folder without
// read permission, stays refused at every scan: what it held is kept as it was, and the rest of the root is scanned to
// the end, deleted files marked missing, rather than every scan of the root ending incomplete.
TEST_F(LibraryScannerTest, AFolderThatMayNotBeListedLeavesTheRestOfTheScanComplete) {
    audio("one.flac");
    const auto two = audio("two.flac");
    const auto refused = dir / "music" / "private";
    fs::create_directories(refused);
    fs::copy_file(testutil::testFile("16-44.1k"), refused / "three.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    ASSERT_EQ(count(store), 3);
    const Denied listing(refused, FILE_LIST_DIRECTORY);
    fs::remove(two);
    const auto report = scanner.scan(root);
    EXPECT_TRUE(report.complete);
    EXPECT_EQ(count(store), 2) << "two.flac marked missing, three.flac kept";
    EXPECT_FALSE(report.diagnostics.empty()) << "the refused folder is told";
}

#if defined(_WIN32)
// A notified folder whose scan did not complete is scanned again, so what changed in it is not left until the next poll.
TEST_F(LibraryScannerTest, ANotifiedFolderWhoseScanDidNotCompleteIsScannedAgain) {
    const auto album = dir / "music" / "album";
    fs::create_directories(album / "locked");
    fs::copy_file(testutil::testFile("16-44.1k"), album / "kept.flac");
    fs::copy_file(testutil::testFile("16-44.1k"), album / "gone.flac");
    fs::copy_file(testutil::testFile("16-44.1k"), album / "locked" / "inside.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(100);
    options.coalesce = std::chrono::milliseconds(100);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 3 && store.scanProgress().scans == 0; }));
    const auto gone = [&] {
        return count(store, "SELECT COUNT(*) FROM files WHERE available=1 AND path LIKE '%gone.flac'") == 0;
    };
    {
        // Held with no sharing, "locked" cannot be listed for the moment, so the scan is not complete.
        const wil::unique_handle held(CreateFileW((album / "locked").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                                  FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        ASSERT_TRUE(held);
        fs::remove(album / "gone.flac");
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        ASSERT_FALSE(gone()) << "an incomplete scan marks nothing missing";
    }
    EXPECT_TRUE(waitFor(gone));
}
#endif

TEST_F(LibraryScannerTest, ANotifiedFolderIsScannedWithoutTheWholeRoot) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(100);
    options.coalesce = std::chrono::milliseconds(100);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store, "SELECT COUNT(*) FROM roots WHERE last_scan IS NOT NULL") == 1; }));
    const auto scanned = count(store, "SELECT last_scan FROM roots");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // a full scan would record a later time
    fs::create_directories(dir / "music" / "new album");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "new album" / "a.flac");
    ASSERT_TRUE(waitFor([&] { return count(store) == 2; }));
    EXPECT_EQ(count(store, "SELECT last_scan FROM roots"), scanned);
    fs::remove(dir / "music" / "new album" / "a.flac");
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    EXPECT_EQ(count(store, "SELECT last_scan FROM roots"), scanned);
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "new album" / "b.flac");
    ASSERT_TRUE(waitFor([&] { return count(store) == 2; }));
    fs::remove_all(dir / "music" / "new album");
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    EXPECT_EQ(count(store, "SELECT last_scan FROM roots"), scanned);
}

// Album artists sort by the sort locale, as the Artists list does, and under ALBUMARTISTSORT where a file has it.
TEST_F(LibraryScannerTest, AlbumsByArtistFollowTheSortLocaleAndTheAlbumArtistSortTag) {
    const auto tagged = [&](const char* name, const char* album, const char* artist, const char* sort) {
        TagLib::FLAC::File tags(audio(name).c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(TagLib::String(album, TagLib::String::UTF8)));
        values.insert("ALBUMARTIST", TagLib::StringList(TagLib::String(artist, TagLib::String::UTF8)));
        if (sort) values.insert("ALBUMARTISTSORT", TagLib::StringList(TagLib::String(sort, TagLib::String::UTF8)));
        tags.setProperties(values);
        ASSERT_TRUE(tags.save());
    };
    tagged("one.flac", "Third", "Zed", nullptr);
    tagged("two.flac", "Second", "\xC3\x89mile", nullptr);
    tagged("three.flac", "First", "The Band", "Band");
    tagged("four.flac", "Fourth", "Adam", nullptr);
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    std::vector<std::string> titles;
    for (const auto& album : browseAlbums(store, AlbumSort::Artist, std::nullopt, 0, 50).albums) titles.push_back(album.title);
    EXPECT_EQ(titles, (std::vector<std::string>{"Fourth", "First", "Second", "Third"}));
    std::vector<std::string> labels;
    for (const auto& initial : albumInitials(store, AlbumSort::Artist)) labels.push_back(initial.label);
    EXPECT_EQ(labels, (std::vector<std::string>{"A", "B", "E", "Z"}));
}

// A folder gone from the disk loses its row once nothing of the library is left in it.
TEST_F(LibraryScannerTest, AFolderGoneFromTheDiskLosesItsRowOnceNothingIsLeftInIt) {
    audio();
    fs::create_directories(dir / "music" / "empty" / "inner");
    fs::create_directories(dir / "music" / "left");
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "left" / "two.flac");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM folders"), 5);
    fs::remove_all(dir / "music" / "empty");
    fs::remove_all(dir / "music" / "left");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM folders"), 3); // left holds its missing file
    store.write([](sqlite::Database& db) { db.exec("UPDATE files SET missing_since=missing_since-40*86400 WHERE available=0"); })
        .get();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM folders"), 2);
}

// A copy that goes on writing does not hold the scan back past its latest start, so the albums it has copied show.
TEST_F(LibraryScannerTest, ChangesThatGoOnDoNotPostponeTheScanPastItsLatestStart) {
    audio();
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(50);
    options.coalesce = std::chrono::milliseconds(400);
    options.latestStart = std::chrono::milliseconds(1000);
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    std::atomic<bool> copying = true;
    std::thread copy([&] {
        for (int file = 0; copying; ++file) {
            std::ofstream(dir / "music" / "album" / ("copied" + std::to_string(file) + ".txt")) << "copied";
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    audio("two.flac");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (count(store) != 2 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool shown = count(store) == 2;
    copying = false;
    copy.join();
    EXPECT_TRUE(shown);
}

// A share that does not answer holds up only its own check: another storage's changes are scanned meanwhile.
TEST_F(LibraryScannerTest, AStorageThatDoesNotAnswerHoldsUpNoOtherStorage) {
    audio();
    fs::create_directories(dir / "share");
    LibraryStore store(dir / "db");
    LibraryScanner scanner(store);
    scanner.addRoot(dir / "music");
    scanner.addRoot(dir / "share");
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::atomic<bool> hanging = false;
    LibraryMonitor::Options options;
    options.pollInterval = std::chrono::milliseconds(0);
    options.offlineInterval = std::chrono::milliseconds(50);
    options.coalesce = std::chrono::milliseconds(100);
    options.reachable = [&hanging, released](const fs::path& path) {
        if (hanging && path.filename() == L"share") released.wait();
        return fs::is_directory(path);
    };
    LibraryMonitor monitor(store, options);
    ASSERT_TRUE(waitFor([&] { return count(store) == 1; }));
    hanging = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // the share's check hangs from now on
    audio("two.flac");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (count(store) != 2 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool scanned = count(store) == 2;
    release.set_value();
    EXPECT_TRUE(scanned);
}
