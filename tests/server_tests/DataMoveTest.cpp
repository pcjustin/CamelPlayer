// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>
#if defined(_WIN32)
#include <windows.h>
#endif

#include <cstdlib>
#include <fstream>
#include <iterator>

#include "Common/settings/Settings.h"
#include "Common/platform/Folders.h"
#include "Common/util/DataMove.h"
#include "TestUtil.h"

namespace fs = std::filesystem;

namespace {

void writeText(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A data folder as the player leaves it, with a library larger than one read of the check.
struct DataFixture {
    fs::path dir, data;
    std::string library = std::string(3 << 20, 'L') + "end";

    explicit DataFixture(const wchar_t* name) : dir(testutil::tempDir() / name), data(dir / L"data") {
        fs::remove_all(dir);
        writeText(data / L"settings.json", "settings");
        writeText(data / L"library.db", library);
        writeText(data / L"thumbs" / L"ab" / L"cover.jpg", "cover");
        writeText(data / L"logs" / L"CamelPlayer.log", "log");
        writeText(data / camel::kMovePending, "D:\\elsewhere");
        fs::create_directories(data / L"crashdumps");
    }
};

} // namespace

TEST(DataMove, CopiesTheWholeFolderAndLeavesTheOriginal) {
    DataFixture f(L"data-move-copy");
    const auto to = f.dir / L"chosen" / L"CamelData";
    uint64_t lastDone = 0, lastTotal = 0;
    EXPECT_FALSE(camel::copyData(f.data, to, [&](uint64_t done, uint64_t total) {
        EXPECT_GE(done, lastDone);
        lastDone = done;
        lastTotal = total;
    }));
    EXPECT_EQ(readText(to / L"settings.json"), "settings");
    EXPECT_EQ(readText(to / L"library.db"), f.library);
    EXPECT_EQ(readText(to / L"thumbs" / L"ab" / L"cover.jpg"), "cover");
    EXPECT_EQ(readText(to / L"logs" / L"CamelPlayer.log"), "log");
    EXPECT_TRUE(fs::is_directory(to / L"crashdumps"));
    EXPECT_FALSE(fs::exists(to / camel::kMovePending));
    EXPECT_EQ(lastDone, lastTotal);
    EXPECT_GT(lastTotal, f.library.size());
    EXPECT_EQ(readText(f.data / L"library.db"), f.library) << "the old folder goes only once the choice is kept";
}

// A file another program holds: nothing is left half copied, and the data stays where it was.
TEST(DataMove, ACopyThatFailsIsRemovedAgain) {
    DataFixture f(L"data-move-fails");
    const auto to = f.dir / L"chosen";
#if defined(_WIN32)
    const HANDLE held = CreateFileW((f.data / L"library.db").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(held, INVALID_HANDLE_VALUE);
    std::string reason;
    const auto failure = camel::copyData(f.data, to, {}, &reason);
    CloseHandle(held);
#else
    fs::permissions(f.data / L"library.db", fs::perms::none);
    std::string reason;
    const auto failure = camel::copyData(f.data, to, {}, &reason);
    fs::permissions(f.data / L"library.db", fs::perms::owner_read | fs::perms::owner_write);
#endif
    ASSERT_TRUE(failure);
    EXPECT_NE(failure->find("library.db"), std::string::npos) << *failure;
    EXPECT_EQ(reason, "copy");
    EXPECT_FALSE(fs::exists(to));
    EXPECT_EQ(readText(f.data / L"library.db"), f.library);
    EXPECT_EQ(readText(f.data / L"settings.json"), "settings");
}

// Made empty by the user's folder dialog: the copy keeps the folder, gone again on a failure, but never removes it.
TEST(DataMove, ACopyIntoAFolderThatIsNoLongerEmptyIsRefused) {
    DataFixture f(L"data-move-not-empty");
    const auto to = f.dir / L"chosen";
    writeText(to / L"mine.txt", "mine");
    std::string reason;
    EXPECT_TRUE(camel::copyData(f.data, to, {}, &reason));
    EXPECT_EQ(reason, "notEmpty");
    EXPECT_EQ(readText(to / L"mine.txt"), "mine");
    EXPECT_FALSE(fs::exists(to / L"settings.json"));
}

TEST(DataMove, RefusesAFolderThatCannotTakeTheData) {
    DataFixture f(L"data-move-refusals");
    using camel::DataMoveRefusal;
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.data), DataMoveRefusal::Same);
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.data / L""), DataMoveRefusal::Same);
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"DATA"), DataMoveRefusal::Same) << "Windows ignores the case";
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.data / L"thumbs" / L"new"), DataMoveRefusal::Inside);
    EXPECT_EQ(camel::refusalToMoveData(f.data / L"thumbs", f.dir), DataMoveRefusal::Inside);
    writeText(f.dir / L"other" / L"mine.txt", "mine");
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"other"), DataMoveRefusal::NotEmpty);
    writeText(f.dir / L"a-file", "file");
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"a-file" / L"under"), DataMoveRefusal::NotWritable);
#if defined(_WIN32)
    EXPECT_EQ(camel::refusalToMoveData(f.data, L"Q:\\no such drive\\CamelData"), DataMoveRefusal::NotWritable);
#else
    EXPECT_EQ(camel::refusalToMoveData(f.data, L"/no such folder/CamelData"), DataMoveRefusal::NotWritable);
#endif
}

// The move is left for the next start in the data folder; one that cannot be written says so rather than restarting for
// nothing (CR3-R06-08).
TEST(DataMove, TheMoveLeftForTheNextStartIsCheckedAsWritten) {
    DataFixture f(L"data-move-mark");
    fs::remove(f.data / camel::kMovePending);
    EXPECT_TRUE(camel::leaveMovePending(f.data, L"D:\\Camel Data"));
    EXPECT_EQ(readText(f.data / camel::kMovePending), "D:\\Camel Data");
    EXPECT_FALSE(camel::leaveMovePending(f.dir / L"gone", L"D:\\Camel Data"));
#if defined(_WIN32)
    const HANDLE held = CreateFileW((f.data / camel::kMovePending).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(held, INVALID_HANDLE_VALUE);
    EXPECT_FALSE(camel::leaveMovePending(f.data, L"E:\\Other")) << "held by another program";
    CloseHandle(held);
#else
    fs::permissions(f.data / camel::kMovePending, fs::perms::owner_read);
    EXPECT_FALSE(camel::leaveMovePending(f.data, L"E:\\Other")) << "not writable";
    fs::permissions(f.data / camel::kMovePending, fs::perms::owner_read | fs::perms::owner_write);
#endif
}

#if defined(_WIN32)
// SQLite's write-ahead log, which the library uses, does not work over a network filesystem (CR3-R06-04).
TEST(DataMove, RefusesAFolderOnANetworkShare) {
    DataFixture f(L"data-move-network");
    EXPECT_EQ(camel::refusalToMoveData(f.data, L"\\\\nas\\music\\CamelData"), camel::DataMoveRefusal::Network);
    EXPECT_EQ(camel::refusalToMoveData(f.data, L"\\\\?\\UNC\\nas\\music\\CamelData"), camel::DataMoveRefusal::Network);
    EXPECT_EQ(camel::refusalToMoveData(f.data, L"\\\\nas\\music\\CamelData\\"), camel::DataMoveRefusal::Network)
        << "a folder holding data there is refused too";
}
#endif

TEST(DataMove, AcceptsANewOrEmptyFolderAndLeavesNoTrace) {
    DataFixture f(L"data-move-accepts");
    fs::create_directories(f.dir / L"empty");
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"empty"), camel::DataMoveRefusal::None);
    EXPECT_TRUE(fs::is_empty(f.dir / L"empty"));
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"new" / L"CamelData"), camel::DataMoveRefusal::None);
    EXPECT_FALSE(fs::exists(f.dir / L"new")) << "the folders made to check it are removed again";
}

// After Windows is installed again, the data the user kept on another drive is taken as it is.
TEST(DataMove, AFolderHoldingDataIsTakenAsItIs) {
    DataFixture f(L"data-move-holds");
    writeText(f.dir / L"kept" / L"library.db", "kept");
    EXPECT_TRUE(camel::holdsData(f.dir / L"kept"));
    EXPECT_EQ(camel::refusalToMoveData(f.data, f.dir / L"kept"), camel::DataMoveRefusal::None);
    EXPECT_FALSE(camel::holdsData(f.dir / L"nothing"));
}

// The choice is kept under a key of the test's own (CAMELPLAYER_KEY), never the user's.
TEST(DataMove, TheChosenFolderIsKeptAndTheDefaultIsNoChoice) {
#if defined(_WIN32)
    const wchar_t* key = L"Software\\CamelPlayerTests\\DataMove";
    ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_KEY", key));
#else
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.DataMove", 1), 0);
#endif
    EXPECT_TRUE(camel::chooseDataFolder(L"D:\\Camel Data"));
    EXPECT_EQ(camel::chosenDataFolder(), fs::path(L"D:\\Camel Data"));
    EXPECT_TRUE(camel::chooseDataFolder(camel::defaultDataFolder() / L""));
    EXPECT_TRUE(camel::chosenDataFolder().empty());
    EXPECT_TRUE(camel::chooseDataFolder({}));
#if defined(_WIN32)
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\CamelPlayerTests");
    SetEnvironmentVariableW(L"CAMELPLAYER_KEY", nullptr);
#else
    unsetenv("CAMELPLAYER_KEY");
#endif
}

// The moved folder's drive taken away while CamelPlayer runs: the data folder is still that one, which cannot be written,
// never an empty path that would put the files in the working directory (CR3-R06-03). A start without it waits for it.
TEST(DataMove, AChosenFolderGoneWhileRunningIsStillTheDataFolder) {
#if defined(_WIN32)
    const wchar_t* key = L"Software\\CamelPlayerTests\\DataGone";
    ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_KEY", key));
#else
    ASSERT_EQ(setenv("CAMELPLAYER_KEY", "CamelPlayerTests.DataGone", 1), 0);
#endif
    const auto chosen = testutil::tempDir() / L"data-gone" / L"CamelData";
    fs::remove_all(chosen.parent_path());
    fs::create_directories(chosen);
    ASSERT_TRUE(camel::chooseDataFolder(chosen));
    EXPECT_EQ(camel::dataDirectory(), chosen);
    fs::remove_all(chosen);
    EXPECT_EQ(camel::dataDirectory(), chosen);
    EXPECT_EQ(camel::settingsPath(), chosen / L"settings.json");
    EXPECT_FALSE(fs::exists(chosen)) << "never made again";
#if defined(_WIN32)
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\CamelPlayerTests");
    SetEnvironmentVariableW(L"CAMELPLAYER_KEY", nullptr);
#else
    unsetenv("CAMELPLAYER_KEY");
#endif
}
