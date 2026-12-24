// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>

#include "Server/Library/DiskTurns.h"
#include "Common/platform/Paths.h"
#include "Server/Library/FileCheck.h"
#include "Server/Library/LibraryViews.h"
#include "Server/Library/LibraryScanner.h"
#include "LameFixture.h"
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
        dir = fs::temp_directory_path() / ("camel_file_check_" + std::to_string(camel::platform::processId()) + "_" +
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
    EXPECT_EQ(damaged.kind, FileProblemKind::Damaged) << "played with silence for the damage, yet found";
    EXPECT_TRUE(firstDamageAt(damaged.detail)) << damaged.detail;
    EXPECT_EQ(firstDamageAt("2 damaged part(s), the first at 83 s"), 83);
    EXPECT_FALSE(firstDamageAt("100 of 200 frames"));
    const auto truncated = checkFile(testutil::testFile("truncated"), {});
    ASSERT_TRUE(truncated.kind);
    EXPECT_NE(*truncated.kind, FileProblemKind::Unreadable) << "it opens, but does not read to its end";
    EXPECT_EQ(*checkFile(testutil::tempDir() / "not-there.flac", {}).kind, FileProblemKind::Unreadable);
}

TEST(FileCheck, ACheckStopsWhenCancelled) {
    EXPECT_TRUE(checkFile(testutil::testFile("24-96k"), [] { return true; }).cancelled);
}

TEST_F(FileCheckTest, ACheckByHandFindsTheDamagedFilesAndChangesNothing) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    const auto before = bytesOf(dir / "music" / "damaged.flac");
    FileChecker::Options options;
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

TEST_F(FileCheckTest, AFileCheckWaitingForPlaybackLeavesTheDriveToOtherReaders) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    scanner.setOneAtATime(root, true);
    std::atomic<bool> reading = false, playing = true;
    FileChecker::Options options;
    std::atomic<int> asked = 0;
    options.playback = [&] {
        PlaybackReads reads;
        reading = ++asked > 1;
        if (reading && playing) reads.files.push_back(dir / "music" / "16-44.1k.flac");
        return reads;
    };
    FileChecker checker(store, options);
    checker.check(true);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!reading && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ASSERT_TRUE(reading);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const auto sameDrive = camel::pathFromUtf8(libraryRoots(store).front().path) / "24-96k.flac";
    ASSERT_TRUE(library::diskTurns().seeks(sameDrive));
    auto other = std::async(std::launch::async, [&] { auto turn = library::diskTurns().turn(sameDrive); });
    const bool turnGiven = other.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    playing = false;
    other.wait();
    scanner.setOneAtATime(root, false);
    EXPECT_TRUE(turnGiven);
    ASSERT_TRUE(ended(checker));
    EXPECT_EQ(checker.progress().problems, 2);
}

TEST_F(FileCheckTest, AMonthlyCheckStoppedWaitsForItsNextMonth) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    std::atomic<int64_t> now = 100LL * 24 * 60 * 60;
    FileChecker::Options options;
    std::atomic<int> asked = 0;
    options.playback = [&] {
        if (++asked <= 3) std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return PlaybackReads();
    };
    options.now = [&] { return now.load(); };
    FileChecker checker(store, options);
    checker.setMonthly(true);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!checker.progress().running && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ASSERT_TRUE(checker.progress().running);
    checker.check(false);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_FALSE(checker.progress().running) << "stopped, it does not start again";
    now += 31LL * 24 * 60 * 60;
    EXPECT_TRUE(ended(checker)) << "a month later it comes again";
}

TEST_F(FileCheckTest, AFileChangedSinceItsCheckIsNoLongerReportedDamaged) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    FileChecker::Options options;
    options.playback = [] { return PlaybackReads(); };
    FileChecker checker(store, options);
    checker.check(true);
    ASSERT_TRUE(ended(checker));
    ASSERT_EQ(fileProblems(store).size(), 2U);
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "music" / "damaged.flac", fs::copy_options::overwrite_existing);
    fs::last_write_time(dir / "music" / "damaged.flac", fs::file_time_type::clock::now());
    ASSERT_TRUE(scanner.scan(root).complete);
    const auto problems = fileProblems(store);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].path.find("truncated.flac"), std::string::npos);
    EXPECT_EQ(checker.progress().problems, 1);
}

TEST(FileCheck, ALossyFileWhoseLengthIsAnEstimateIsNotCalledCutShort) {
    const auto file = testutil::tempDir() / "file_check_vbr_untagged.mp3";
    std::vector<int32_t> samples(size_t{2} * 44100 * 20, 0);
    uint32_t noise = 1;
    for (size_t i = samples.size() / 4; i < samples.size(); ++i) {
        noise = noise * 1664525U + 1013904223U;
        samples[i] = int32_t(int16_t(noise >> 16)) * int32_t((i / 88200) % 2);
    }
    testutil::writeMp3(file, samples, 44100, 16, 2, false, true);
    const auto verdict = checkFile(file, {});
    std::error_code error;
    fs::remove(file, error);
    EXPECT_FALSE(verdict.kind) << verdict.detail;
}

TEST_F(FileCheckTest, FilesThatCannotBeReachedAreNotPassedAsSound) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    ASSERT_TRUE(scanner.scan(scanner.addRoot(dir / "music")).complete);
    fs::rename(dir / "music", dir / "away");
    FileChecker::Options options;
    options.playback = [] { return PlaybackReads(); };
    FileChecker checker(store, options);
    checker.check(true);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_TRUE(checker.progress().running);
    EXPECT_EQ(checker.progress().checked, 0);
    store.write([](sqlite::Database& db) { db.exec("UPDATE roots SET online=0"); }).get();
    std::this_thread::sleep_for(std::chrono::seconds(3));
    EXPECT_TRUE(checker.progress().running);
    fs::rename(dir / "away", dir / "music");
    store.write([](sqlite::Database& db) { db.exec("UPDATE roots SET online=1"); }).get();
    ASSERT_TRUE(ended(checker));
    EXPECT_EQ(checker.progress().problems, 2);
}

TEST_F(FileCheckTest, AFileReplacedByRenamingIsAnotherFile) {
    LibraryStore store(dir / "data");
    LibraryScanner scanner(store);
    const auto root = scanner.addRoot(dir / "music");
    ASSERT_TRUE(scanner.scan(root).complete);
    FileChecker::Options options;
    options.playback = [] { return PlaybackReads(); };
    {
        FileChecker checker(store, options);
        checker.check(true);
        ASSERT_TRUE(ended(checker));
    }
    ASSERT_EQ(fileProblems(store).size(), 2U);
    store
        .write([](sqlite::Database& db) {
            db.exec("UPDATE tracks SET rg_analysis_gain=-6.0,rg_analysis_peak=0.9 WHERE file_id=(SELECT id FROM files WHERE "
                    "path LIKE '%damaged.flac')");
        })
        .get();
    const auto id = [&] {
        return store.openReader().scalar("SELECT id FROM files WHERE available=1 AND path LIKE '%damaged.flac'");
    };
    const auto before = id();
    fs::copy_file(testutil::testFile("16-44.1k"), dir / "new.flac");
    fs::rename(dir / "new.flac", dir / "music" / "damaged.flac");
    fs::last_write_time(dir / "music" / "damaged.flac", fs::file_time_type::clock::now());
    ASSERT_TRUE(scanner.scan(root).complete);
    EXPECT_EQ(id(), before);
    const auto problems = fileProblems(store);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].path.find("truncated.flac"), std::string::npos);
    EXPECT_EQ(store.openReader().scalar("SELECT COUNT(*) FROM tracks WHERE rg_analysis_gain IS NOT NULL"), 0);
}
