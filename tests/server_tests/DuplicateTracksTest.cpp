// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>

#include <taglib/flacfile.h>
#include <taglib/tpropertymap.h>

#include "Server/Library/LibraryBrowse.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"
#include "TestUtil.h"

using namespace camel::server;
namespace fs = std::filesystem;

namespace {

class DuplicateTracksTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("camel_duplicates_" + std::to_string(camel::platform::processId()) + "_" +
                                           ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        add("music/album/song.flac", "16-44.1k", "Song", "Album");
        fs::create_directories(dir / "music" / "copy");
        fs::copy_file(dir / "music" / "album" / "song.flac", dir / "music" / "copy" / "song.flac");
        add("music/hires/song.flac", "24-96k", "Song", "Album (Hi-Res)");
        add("music/live/song.flac", "no-md5", "Song", "Live");
        add("music/other/tune.flac", "16-44.1k", "Tune", "Other");
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    void add(const char* path, const char* source, const char* title, const char* album) {
        const auto file = dir / path;
        fs::create_directories(file.parent_path());
        fs::copy_file(testutil::testFile(source), file);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("TITLE", TagLib::StringList(title));
        values.insert("ARTIST", TagLib::StringList("Ann"));
        values.insert("ALBUM", TagLib::StringList(album));
        ASSERT_TRUE(tags.setProperties(values).isEmpty());
        ASSERT_TRUE(tags.save());
    }

    fs::path dir;
};

int64_t trackCount(LibraryStore& store) {
    return browseTrackRows(store, TrackSort::Title, false, std::nullopt, 0, 100).total;
}

} // namespace

TEST_F(DuplicateTracksTest, CopiesAndOtherEncodingsAreOneRecordingAndAnotherTakeIsNot) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto health = libraryHealth(store);
    ASSERT_EQ(health.duplicatesCount, 1);
    ASSERT_EQ(health.duplicates.size(), 1U);
    const auto& group = health.duplicates[0];
    ASSERT_EQ(group.copies.size(), 3U) << "the copy and the hi-res file, not the one-second live take";
    EXPECT_FALSE(group.identical) << "the hi-res file is another encoding";
    for (const auto& copy : group.copies) {
        EXPECT_EQ(copy.track.title, "Song");
        EXPECT_GT(copy.size, 0);
        EXPECT_FALSE(copy.hidden);
        EXPECT_EQ(copy.track.path.find("live"), std::string::npos);
    }
    EXPECT_TRUE(std::ranges::any_of(group.copies, [](const LibraryDuplicate& c) { return c.bitsPerSample == 24; }));
}

TEST_F(DuplicateTracksTest, AHiddenCopyLeavesTheListingsUntilShownAgain) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto copies = libraryHealth(store).duplicates.at(0).copies;
    const auto hires = std::ranges::find_if(copies, [](const LibraryDuplicate& c) { return c.bitsPerSample == 24; });
    ASSERT_NE(hires, copies.end());
    std::vector<int64_t> others;
    for (const auto& c : copies)
        if (c.track.id != hires->track.id) others.push_back(c.track.id);
    EXPECT_EQ(trackCount(store), 5);

    hideDuplicates(store, hires->track.id, others);
    EXPECT_EQ(trackCount(store), 3) << "the two 16-bit copies are hidden";
    EXPECT_EQ(searchTracks(store, "song", 0, 50, std::nullopt).total, 2) << "the hi-res file and the live take";
    const auto after = libraryHealth(store);
    EXPECT_EQ(after.duplicatesCount, 0) << "put right";
    ASSERT_EQ(after.duplicates.size(), 1U) << "still listed, to show the copies again";
    EXPECT_EQ(std::ranges::count_if(after.duplicates[0].copies, [](const LibraryDuplicate& c) { return c.hidden; }), 2);
    EXPECT_TRUE(fs::exists(dir / "music" / "copy" / "song.flac")) << "no file is deleted";

    store.write([](sqlite::Database& db) { db.exec("DELETE FROM app_state WHERE key LIKE 'library_album_grouping:%'"); }).get();
    ASSERT_TRUE(scanner.scan(1).complete);
    EXPECT_EQ(trackCount(store), 3);

    showDuplicates(store, others);
    EXPECT_EQ(trackCount(store), 5);
    EXPECT_EQ(libraryHealth(store).duplicatesCount, 1);
}

TEST_F(DuplicateTracksTest, AHiddenCopyShowsAgainOnceTheCopyKeptIsGone) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto copies = libraryHealth(store).duplicates.at(0).copies;
    const auto hires = std::ranges::find_if(copies, [](const LibraryDuplicate& c) { return c.bitsPerSample == 24; });
    ASSERT_NE(hires, copies.end());
    std::vector<int64_t> others;
    for (const auto& c : copies)
        if (c.track.id != hires->track.id) others.push_back(c.track.id);
    hideDuplicates(store, hires->track.id, others);
    ASSERT_EQ(trackCount(store), 3);
    fs::remove(dir / "music" / "hires" / "song.flac");
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(trackCount(store), 4) << "the two copies hidden for the hi-res file are listed again";
    const auto health = libraryHealth(store);
    EXPECT_EQ(health.duplicatesCount, 1) << "the two left are duplicates again";
}

TEST_F(DuplicateTracksTest, KeepingAnotherCopyAfterwardsShowsThatOne) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto copies = libraryHealth(store).duplicates.at(0).copies;
    const auto hideAllBut = [&](int64_t kept) {
        std::vector<int64_t> others;
        for (const auto& copy : copies)
            if (copy.track.id != kept) others.push_back(copy.track.id);
        hideDuplicates(store, kept, others);
    };
    hideAllBut(copies[0].track.id);
    hideAllBut(copies[1].track.id);
    EXPECT_EQ(trackCount(store), 3);
    const auto health = libraryHealth(store);
    for (const auto& copy : health.duplicates.at(0).copies)
        EXPECT_EQ(copy.hidden, copy.track.id != copies[1].track.id);
}
