// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include <taglib/flacfile.h>
#include <taglib/tpropertymap.h>

#include "Common/util/AsciiCase.h"
#include "Server/Api/ApiTypesJson.h"
#include "Common/platform/Paths.h"
#include "Server/Library/LibraryScanner.h"
#include "Server/Library/LibraryViews.h"
#include "TestUtil.h"

using namespace camel::server;
namespace fs = std::filesystem;

namespace {

class LibraryHealthTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("camel_library_health_" + std::to_string(camel::platform::processId()) + "_" +
                                           ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        add("music/gaps/1.flac", "Gaps", "Ann", "1", "One");
        add("music/gaps/2.flac", "Gaps", "Ann", "2", "Two");
        add("music/gaps/4.flac", "Gaps", "Ann", "4", "Four");
        add("music/gaps/4b.flac", "Gaps", "Ann", "4", "Four again");
        add("music/whole/1.flac", "Whole", "Bob", "1", "First");
        add("music/whole/2.flac", "Whole", "Bob", "2", "");
        add("music/whole/3.flac", "Whole", "", "3", "Third");
        std::ofstream(dir / "music" / "whole" / "cover.jpg", std::ios::binary) << std::string("\xFF\xD8\xFF\xE0", 4);
        std::ofstream(dir / "music" / "whole" / "broken.flac", std::ios::binary) << "not audio at all";
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    void add(const char* path, const char* album, const char* artist, const char* number, const char* title,
             const char* disc = nullptr) {
        const auto file = dir / path;
        fs::create_directories(file.parent_path());
        fs::copy_file(testutil::testFile("16-44.1k"), file);
        TagLib::FLAC::File tags(file.c_str());
        TagLib::PropertyMap values;
        values.insert("ALBUM", TagLib::StringList(album));
        values.insert("ALBUMARTIST", TagLib::StringList("Ann"));
        if (*artist) values.insert("ARTIST", TagLib::StringList(artist));
        if (*title) values.insert("TITLE", TagLib::StringList(title));
        values.insert("TRACKNUMBER", TagLib::StringList(number));
        if (disc) values.insert("DISCNUMBER", TagLib::StringList(disc));
        ASSERT_TRUE(tags.setProperties(values).isEmpty());
        ASSERT_TRUE(tags.save());
    }

    fs::path dir;
};

} // namespace

TEST_F(LibraryHealthTest, ListsWhatNeedsPuttingRight) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto health = libraryHealth(store);

    ASSERT_EQ(health.noCoverCount, 1);
    ASSERT_EQ(health.noCover.size(), 1U);
    EXPECT_EQ(health.noCover[0].album.title, "Gaps") << "Whole has a cover.jpg";
    EXPECT_EQ(health.noCover[0].folder, "music › gaps");

    ASSERT_EQ(health.untaggedCount, 2);
    ASSERT_EQ(health.untagged.size(), 2U);
    EXPECT_TRUE(health.untagged[0].title) << "whole/2.flac has no title";
    EXPECT_FALSE(health.untagged[0].artist);
    EXPECT_TRUE(health.untagged[1].artist) << "whole/3.flac has no artist";
    EXPECT_NE(health.untagged[0].album, 0);
    EXPECT_NE(health.untagged[0].track.path.find("whole"), std::string::npos);
    EXPECT_EQ(health.untagged[0].track.path.rfind("\\?\\", 0), std::string::npos) << "the file's own spelling, not the key";

    ASSERT_EQ(health.numberingCount, 1);
    ASSERT_EQ(health.numbering.size(), 1U);
    EXPECT_EQ(health.numbering[0].album.album.title, "Gaps");
    EXPECT_EQ(health.numbering[0].album.folder, "music › gaps");
    EXPECT_EQ(health.numbering[0].missing, (std::vector<LibraryNumberGap>{{1, 3}}));
    EXPECT_EQ(health.numbering[0].repeated, (std::vector<LibraryNumberGap>{{1, 4}}));

    ASSERT_EQ(health.unreadableCount, 1);
    ASSERT_EQ(health.unreadable.size(), 1U);
    EXPECT_NE(health.unreadable[0].path.find("broken.flac"), std::string::npos);
    EXPECT_FALSE(health.unreadable[0].damaged) << "the scan could not read it";
}

TEST_F(LibraryHealthTest, FilesTheCheckFoundDamagedAreListedAndAListIsCappedButCounted) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    store
        .write([](sqlite::Database& db) {
            db.exec(
                "INSERT INTO file_checks(file_id,checked_at,run,problem,detail) SELECT id,1,1,4,'FLAC MD5 mismatch' FROM files "
                "WHERE path LIKE '%gaps%1.flac'");
        })
        .get();
    const auto health = libraryHealth(store, 1);
    EXPECT_EQ(health.unreadableCount, 2);
    ASSERT_EQ(health.unreadable.size(), 1U) << "at most the limit listed";
    const auto all = libraryHealth(store);
    ASSERT_EQ(all.unreadable.size(), 2U);
    const auto damaged = std::ranges::find_if(all.unreadable, [](const LibraryUnreadable& f) { return f.damaged.has_value(); });
    ASSERT_NE(damaged, all.unreadable.end());
    EXPECT_EQ(*damaged->damaged, FileProblemKind::ChecksumMismatch);
    EXPECT_EQ(health.untaggedCount, 2);
    EXPECT_EQ(health.untagged.size(), 1U);
}

TEST_F(LibraryHealthTest, TheReportCrossesTheServerApiWhole) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    store
        .write([](sqlite::Database& db) {
            db.exec("INSERT INTO file_checks(file_id,checked_at,run,problem) SELECT id,1,1,2 FROM files WHERE path LIKE "
                    "'%gaps%2.flac'");
        })
        .get();
    const auto health = libraryHealth(store);
    const auto read = nlohmann::json(health).get<LibraryHealth>();
    EXPECT_EQ(read.revision, health.revision);
    ASSERT_EQ(read.noCover.size(), health.noCover.size());
    EXPECT_EQ(read.noCover[0].folder, health.noCover[0].folder);
    ASSERT_EQ(read.numbering.size(), 1U);
    EXPECT_EQ(read.numbering[0].missing, health.numbering[0].missing);
    EXPECT_EQ(read.numbering[0].album.folder, health.numbering[0].album.folder);
    EXPECT_EQ(read.untagged.size(), health.untagged.size());
    ASSERT_EQ(read.unreadable.size(), 2U);
    EXPECT_EQ(read.unreadable[0].damaged, health.unreadable[0].damaged);
    EXPECT_EQ(read.unreadable[1].damaged, health.unreadable[1].damaged);
}

TEST_F(LibraryHealthTest, NumbersCarriedOnAcrossDiscsAreNoGap) {
    add("music/box/1.flac", "Box", "Ann", "1", "One", "1");
    add("music/box/2.flac", "Box", "Ann", "2", "Two", "1");
    add("music/box/3.flac", "Box", "Ann", "3", "Three", "2");
    add("music/box/4.flac", "Box", "Ann", "4", "Four", "2");
    add("music/set/1.flac", "Set", "Ann", "1", "One", "1");
    add("music/set/2.flac", "Set", "Ann", "2", "Two", "1");
    add("music/set/4.flac", "Set", "Ann", "4", "Four", "2");
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto health = libraryHealth(store);
    const auto of = [&](const char* title) {
        return std::ranges::find_if(health.numbering, [&](const LibraryNumbering& n) { return n.album.album.title == title; });
    };
    EXPECT_EQ(of("Box"), health.numbering.end()) << "disc 2 goes on from disc 1's 2";
    ASSERT_NE(of("Set"), health.numbering.end());
    EXPECT_EQ(of("Set")->missing, (std::vector<LibraryNumberGap>{{2, 3}})) << "disc 2 goes on from 2 but skips 3";
}

TEST_F(LibraryHealthTest, ACoverInADiscFolderIsTheAlbumsCover) {
    const auto image = [&](const char* path) {
        std::ofstream(dir / "music" / path, std::ios::binary) << std::string("\xFF\xD8\xFF\xE0", 4);
    };
    for (const char* album : {"box", "set"})
        for (const char* disc : {"CD1", "CD2"}) {
            add((std::string("music/") + album + "/" + disc + "/1.flac").c_str(), album, "Ann", "1", disc);
            image((std::string(album) + "/" + disc + "/cover.jpg").c_str());
        }
    image("set/cover.jpg");
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto health = libraryHealth(store);
    ASSERT_EQ(health.noCoverCount, 1);
    EXPECT_EQ(health.noCover[0].album.title, "Gaps");
    auto reader = store.openReader();
    auto covers = reader.prepare(
        "SELECT f.path FROM albums a JOIN covers c ON c.id=a.cover_id JOIN files f ON f.id=c.file_id WHERE c.source='folder' AND "
        "a.title IN('box','set')");
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(covers.step());
        const auto file = fs::path(camel::pathFromUtf8(covers.text(0)));
        EXPECT_TRUE(camel::sameTextIgnoringAsciiCase(file.parent_path().filename().string(), "cd1")) << file;
    }
    EXPECT_FALSE(covers.step());
}
