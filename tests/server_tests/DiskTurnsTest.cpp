// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A hard disk is read by one reader at a time; several reading files spread over it at once made its heads seek back and
// forth through a first scan (OP-R135). An SSD and a NAS keep their parallel reads.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "Common/platform/Paths.h"
#include "Common/platform/Storage.h"
#include "Server/Library/DiskTurns.h"

using camel::server::library::DiskTurns;

namespace {

// The storage of a fake path is its first letter; "h" stands for a hard disk.
DiskTurns fakeDisks() {
    return DiskTurns([](const std::filesystem::path& file) { return camel::utf8Of(file).substr(0, 1); },
                     [](const std::filesystem::path& file) { return file.wstring().starts_with(L"h"); });
}

// Whether a second reader of `second` gets its turn while a first holds one on `first`.
bool readsBeside(DiskTurns& turns, const wchar_t* first, const wchar_t* second) {
    auto held = turns.turn(first);
    auto other = std::async(std::launch::async, [&] { const auto turn = turns.turn(second); });
    const bool beside = other.wait_for(std::chrono::milliseconds(200)) == std::future_status::ready;
    if (held.owns_lock()) held.unlock(); // so a reader still waiting gets its turn and the future can end
    other.wait();
    return beside;
}

} // namespace

TEST(DiskTurns, AHardDiskIsReadByOneReaderAtATime) {
    auto turns = fakeDisks();
    EXPECT_TRUE(turns.seeks(L"h:\\music\\a.flac"));
    EXPECT_FALSE(turns.seeks(L"s:\\music\\a.flac"));
    EXPECT_FALSE(readsBeside(turns, L"h:\\music\\a.flac", L"h:\\music\\b.flac")) << "the second waits for the first";
}

TEST(DiskTurns, AnSsdANasAndAnotherDiskReadBeside) {
    auto turns = fakeDisks();
    EXPECT_TRUE(readsBeside(turns, L"s:\\music\\a.flac", L"s:\\music\\b.flac"));
    EXPECT_TRUE(readsBeside(turns, L"n:\\share\\a.flac", L"n:\\share\\b.flac"));
    EXPECT_TRUE(readsBeside(turns, L"h:\\music\\a.flac", L"s:\\music\\b.flac")) << "each drive has its own turn";
    EXPECT_FALSE(turns.turn(L"s:\\music\\a.flac").owns_lock()) << "a drive that does not seek takes no lock";
}

TEST(DiskTurns, TheTurnPassesOnWhenTheReaderIsDone) {
    auto turns = fakeDisks();
    std::atomic<int> reading = 0, most = 0;
    std::vector<std::future<void>> readers;
    readers.reserve(4);
    for (int i = 0; i < 4; ++i)
        readers.push_back(std::async(std::launch::async, [&] {
            const auto turn = turns.turn(L"h:\\music\\a.flac");
            most = std::max(most.load(), ++reading);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            --reading;
        }));
    for (auto& reader : readers) reader.get();
    EXPECT_EQ(most.load(), 1);
}

// A share never counts as seeking, nor a path that names no drive; a local drive answers as Windows reports it.
TEST(DiskTurns, WindowsSaysWhichDrivesSeek) {
    EXPECT_NO_THROW(camel::platform::hasSeekPenalty(std::filesystem::temp_directory_path()));
    EXPECT_FALSE(camel::platform::hasSeekPenalty(L"\\\\localhost\\c$\\"));
    EXPECT_FALSE(camel::platform::hasSeekPenalty(L"no such drive"));
}

// A NAS of hard disks is set to be read one at a time, as the system cannot tell; an SSD can be set back to parallel reads.
TEST(DiskTurns, ALibraryFolderSetsItsOwnWay) {
    auto turns = fakeDisks();
#if defined(_WIN32)
    turns.choose(L"N:\\Share\\Music", true);
    EXPECT_TRUE(turns.seeks(L"n:\\share\\music\\a.flac")) << "whatever the case of its letters";
    EXPECT_FALSE(turns.seeks(L"n:\\share\\musicals\\a.flac")) << "only the folder itself and below";
    EXPECT_FALSE(readsBeside(turns, L"n:\\share\\music\\a.flac", L"n:\\share\\music\\b.flac"));
    turns.choose(L"h:\\music\\", false);
    EXPECT_FALSE(turns.seeks(L"h:\\music\\a.flac"));
    EXPECT_TRUE(turns.seeks(L"h:\\other\\a.flac"));
    turns.choose(L"h:\\music", std::nullopt);
    EXPECT_TRUE(turns.seeks(L"h:\\music\\a.flac")) << "back to what the drive says";
#else
    turns.choose(L"N/Share/Music", true);
    EXPECT_TRUE(turns.seeks(L"n/share/music/a.flac")) << "whatever the case of its letters";
    EXPECT_FALSE(turns.seeks(L"n/share/musicals/a.flac")) << "only the folder itself and below";
    EXPECT_FALSE(readsBeside(turns, L"n/share/music/a.flac", L"n/share/music/b.flac"));
    turns.choose(L"h/music/", false);
    EXPECT_FALSE(turns.seeks(L"h/music/a.flac"));
    EXPECT_TRUE(turns.seeks(L"h/other/a.flac"));
    turns.choose(L"h/music", std::nullopt);
    EXPECT_TRUE(turns.seeks(L"h/music/a.flac")) << "back to what the drive says";
#endif
}
