// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The library's files checked whole (OP-R147): damaged and cut files are found, sound ones pass, nothing is changed,
// and the monthly check reads only while nothing plays.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "Server/Library/FileCheck.h"
#include "Server/Library/LibraryScanner.h"
#include "TestUtil.h"

using namespace camel::server;
namespace fs = std::filesystem;

namespace {

std::string bytesOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

class FileCheckTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("camel_file_check_" + std::to_string(GetCurrentProcessId()) + "_" +
                                           ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        fs::create_directories(dir / "music");
        for (const char* name : {"16-44.1k", "24-96k", "damaged", "truncated"})
            fs::copy_file(testutil::testFile(name), dir / "music" / (std::string(name) + ".flac"));
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    // Waits for the check to end, or for `limit`.
    static bool ended(const FileChecker& checker, std::chrono::seconds limit = std::chrono::seconds(60)) {
        const auto until = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < until) {
            if (const auto p = checker.progress(); !p.running && p.completed) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    fs::path dir;
};

} // namespace

TEST(FileCheck, SoundFilesPassAndDamagedOnesAreFound) {
    EXPECT_FALSE(checkFile(testutil::testFile("16-44.1k"), {}).kind);
    EXPECT_FALSE(checkFile(testutil::testFile("no-md5"), {}).kind) << "a FLAC without an MD5 is read to its end";
    EXPECT_FALSE(checkFile(testutil::testFile("trailing"), {}).kind) << "bytes after the last frame are no damage";
    const auto damaged = checkFile(testutil::testFile("damaged"), {});
    ASSERT_TRUE(damaged.kind);
    EXPECT_NE(*damaged.kind, FileProblemKind::Unreadable);
    const auto truncated = checkFile(testutil::testFile("truncated"), {});
    ASSERT_TRUE(truncated.kind);
    EXPECT_NE(*truncated.kind, FileProblemKind::Unreadable) << "it opens, but does not read to its end";
    EXPECT_EQ(*checkFile(testutil::tempDir() / "not-there.flac", {}).kind, FileProblemKind::Unreadable);
}

TEST(FileCheck, ACheckStopsWhenCancelled) {
    EXPECT_TRUE(checkFile(testutil::testFile("24-96k"), {}, [] { return true; }).cancelled);
}

TEST_F(FileCheckTest, ACheckByHandFindsTheDamagedFilesAndChangesNothing) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto before = bytesOf(dir / "music" / "damaged.flac");
    FileChecker::Options options;
    options.decoders = [] { return camel::DecoderByFormat(); };
    options.playback = [] { return PlaybackReads(); };
    FileChecker checker(store, options);
    EXPECT_FALSE(checker.progress().running);
    EXPECT_EQ(checker.progress().total, 4);
    checker.check(true);
    ASSERT_TRUE(ended(checker));
    const auto progress = checker.progress();
    EXPECT_EQ(progress.problems, 2);
    const auto problems = fileProblems(store);
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_NE(problems[0].path.find("damaged.flac"), std::string::npos);
    EXPECT_NE(problems[1].path.find("truncated.flac"), std::string::npos);
    EXPECT_NE(problems[1].kind, FileProblemKind::Unreadable);
    EXPECT_EQ(bytesOf(dir / "music" / "damaged.flac"), before) << "nothing is changed";
}

TEST_F(FileCheckTest, TheMonthlyCheckWaitsWhilePlaybackRunsAndComesMonthly) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    std::atomic<bool> playing = true;
    std::atomic<int64_t> now = 100LL * 24 * 60 * 60;
    FileChecker::Options options;
    options.decoders = [] { return camel::DecoderByFormat(); };
    options.playback = [&] {
        PlaybackReads reads;
        if (playing) reads.files.push_back(dir / "elsewhere.flac");
        return reads;
    };
    options.now = [&] { return now.load(); };
    FileChecker checker(store, options);
    checker.setMonthly(true);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_FALSE(checker.progress().running) << "nothing starts while anything plays";
    EXPECT_EQ(checker.progress().completed, 0);
    playing = false;
    ASSERT_TRUE(ended(checker));
    const auto first = checker.progress().completed;
    EXPECT_EQ(first, now.load());
    now += 10LL * 24 * 60 * 60;
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_EQ(checker.progress().completed, first) << "not again within the month";
    now += 25LL * 24 * 60 * 60;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (checker.progress().completed == first && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(checker.progress().completed, now.load()) << "once a month";
}
