// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Albums merged by hand (OP-R137): kept in the library, never written to the files, through rescans and rebuilds, and
// taken apart again by Unmerge.
#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include <taglib/flacfile.h>
#include <taglib/tpropertymap.h>

#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"
#include "TestUtil.h"

using namespace camel::server;
namespace fs = std::filesystem;

namespace {

class AlbumMergeTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("camel_album_merge_" + std::to_string(GetCurrentProcessId()) + "_" +
                                           ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        add("music/alpha/1.flac", "Alpha", "Ann", "1");
        add("music/alpha/2.flac", "Alpha", "Ann", "2");
        add("music/alpha bonus/1.flac", "Alpha (Bonus Tracks)", "Ann", "1");
        add("music/beta/1.flac", "Beta", "Bob", "1");
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    void add(const char* path, const char* album, const char* artist, const char* number) {
        const auto file = dir / path;
        fs::create_directories(file.parent_path());
        fs::copy_file(testutil::testFile("16-44.1k"), file);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(album));
        values.insert("ARTIST", TagLib::StringList(artist));
        values.insert("TRACKNUMBER", TagLib::StringList(number));
        ASSERT_TRUE(tags.setProperties(values).isEmpty());
        ASSERT_TRUE(tags.save());
    }

    int64_t albumId(LibraryStore& store, const char* title) {
        auto row = store.openReader().prepare("SELECT id FROM albums WHERE title=?");
        row.bind(1, std::string(title));
        return row.step() ? row.integer(0) : 0;
    }

    fs::path dir;
};

int64_t count(LibraryStore& store, const char* sql) {
    return store.openReader().scalar(sql).value_or(-1);
}

} // namespace

TEST_F(AlbumMergeTest, MergedAlbumsStayOneThroughARebuildUntilUnmerged) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto alpha = albumId(store, "Alpha"), bonus = albumId(store, "Alpha (Bonus Tracks)");
    ASSERT_NE(alpha, 0);
    ASSERT_NE(bonus, 0);

    scanner.mergeAlbums(alpha, {bonus});
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 2) << "Alpha with its bonus, and Beta";
    EXPECT_EQ(albumId(store, "Alpha"), alpha) << "the album merged into keeps its id, favorite and plays";
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id=(SELECT id FROM albums WHERE title='Alpha')"), 3);
    EXPECT_EQ(count(store, "SELECT disc_shift FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.path LIKE '%bonus%'"), 1)
        << "the bonus disc follows the album's own";
    EXPECT_EQ(albumsMergedInto(store, alpha), 1);
    const auto detail = albumDetail(store, alpha);
    ASSERT_EQ(detail.tracks.size(), 3U);
    EXPECT_EQ(detail.tracks.front().disc, 1) << "the album kept, without a disc number, as the first disc";
    EXPECT_EQ(detail.tracks.back().disc, 2) << "listed as the second disc";

    // Grouped again from scratch, as a later version's rules or Rebuild the library would, it stays merged.
    store
        .write([&](sqlite::Database& db) {
            db.prepare("DELETE FROM app_state WHERE key=?").bind(1, "library_album_grouping:" + std::to_string(root)).run();
        })
        .get();
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 2);

    scanner.unmergeAlbum(alpha);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 3);
    EXPECT_NE(albumId(store, "Alpha (Bonus Tracks)"), 0);
    EXPECT_EQ(count(store, "SELECT MAX(disc_shift) FROM tracks"), 0);
    EXPECT_EQ(albumsMergedInto(store, albumId(store, "Alpha")), 0);
}

TEST_F(AlbumMergeTest, LikelySameAlbumsAreSuggestedFirst) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto likely = mergeCandidates(store, albumId(store, "Alpha"));
    ASSERT_FALSE(likely.empty());
    EXPECT_EQ(likely.front().album.title, "Alpha (Bonus Tracks)") << "the same title once its note is left out";
    EXPECT_EQ(likely.front().folder, "music \u203A alpha bonus") << "its folder, after its parent's, as on disk";
    for (const auto& candidate : likely) EXPECT_NE(candidate.album.title, "Beta") << "another title by another artist";
    EXPECT_EQ(mergeTitle(L"Alpha (Bonus Tracks)"), L"alpha");
    EXPECT_EQ(mergeTitle(L"Kimi no Na wa [Disc 2]"), L"kimi no na wa");
    EXPECT_EQ(mergeTitle(L"\x541b\x306e\x540d\x306f\x3002\x3010Hi-Res\x3011"), L"\x541b\x306e\x540d\x306f\x3002");
}

namespace {

int64_t trackId(LibraryStore& store, const char* fileLike) {
    auto row = store.openReader().prepare("SELECT t.id FROM tracks t JOIN files f ON f.id=t.file_id WHERE f.path LIKE ?");
    row.bind(1, std::string(fileLike));
    return row.step() ? row.integer(0) : 0;
}

void regroup(LibraryStore& store, LibraryScanner& scanner, int64_t root) {
    store
        .write([&](sqlite::Database& db) {
            db.prepare("DELETE FROM app_state WHERE key=?").bind(1, "library_album_grouping:" + std::to_string(root)).run();
        })
        .get();
    ASSERT_TRUE(scanner.scan(root).complete);
}

} // namespace

// Tracks split into an album of their own stay so through a rebuild, until Undo split on either album (OP-R138).
TEST_F(AlbumMergeTest, SplitTracksKeepAnAlbumOfTheirOwnUntilUndone) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto alpha = albumId(store, "Alpha");
    scanner.splitTracks({trackId(store, "%alpha%2.flac")}, "Alpha Live");
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 4);
    EXPECT_EQ(albumId(store, "Alpha"), alpha) << "the tracks that stay keep the album's id, favorite and plays";
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id=(SELECT id FROM albums WHERE title='Alpha Live')"), 1);
    EXPECT_TRUE(albumHasSplit(store, alpha));
    regroup(store, scanner, root);
    EXPECT_NE(albumId(store, "Alpha Live"), 0) << "kept through a rebuild";

    scanner.undoSplit(albumId(store, "Alpha Live"));
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM albums"), 3);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM tracks WHERE album_id=(SELECT id FROM albums WHERE title='Alpha')"), 2);
    EXPECT_FALSE(albumHasSplit(store, albumId(store, "Alpha")));

    scanner.splitTracks({trackId(store, "%alpha%2.flac")}, "Alpha Live");
    scanner.undoSplit(albumId(store, "Alpha"));
    EXPECT_EQ(albumId(store, "Alpha Live"), 0) << "undone from the album it was split from as well";
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM track_corrections"), 0);
}

// A disc set by hand takes the place of the one the tags give, through a rebuild, until restored.
TEST_F(AlbumMergeTest, ADiscSetByHandStaysUntilRestored) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto two = trackId(store, "%alpha%2.flac");
    scanner.setTrackDisc({two}, 3);
    regroup(store, scanner, root);
    auto detail = albumDetail(store, albumId(store, "Alpha"));
    ASSERT_EQ(detail.tracks.size(), 2U);
    EXPECT_EQ(detail.tracks.back().disc, 3);
    EXPECT_EQ(detail.album.discs, 3);
    EXPECT_THROW(scanner.setTrackDisc({two}, 0), std::invalid_argument);
    scanner.setTrackDisc({two}, std::nullopt);
    detail = albumDetail(store, albumId(store, "Alpha"));
    EXPECT_NE(detail.tracks.back().disc, 3);
    EXPECT_EQ(count(store, "SELECT COUNT(*) FROM track_corrections"), 0);
}
