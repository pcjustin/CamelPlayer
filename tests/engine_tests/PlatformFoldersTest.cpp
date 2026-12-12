// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdlib>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "Common/platform/Environment.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "TestUtil.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

constexpr char kVariable[] = "CAMELPLAYER_PLATFORM_TEST";

class EnvironmentTest : public ::testing::Test {
protected:
#if defined(_WIN32)
    ~EnvironmentTest() override { SetEnvironmentVariableW(L"CAMELPLAYER_PLATFORM_TEST", nullptr); }
    static void set(const wchar_t* value) { ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_PLATFORM_TEST", value)); }
#else
    ~EnvironmentTest() override { unsetenv(kVariable); }
    static void set(const wchar_t* value) { ASSERT_EQ(setenv(kVariable, fs::path(value).string().c_str(), 1), 0); }
#endif
};

} // namespace

TEST_F(EnvironmentTest, AMissingVariableIsNoTextAndAnEmptyPath) {
    EXPECT_EQ(platform::environmentText(kVariable), std::nullopt);
    EXPECT_TRUE(platform::environmentPath(kVariable).empty());
}

TEST_F(EnvironmentTest, AnEmptyVariableIsEmptyText) {
    set(L"");
    EXPECT_EQ(platform::environmentText(kVariable), "");
    EXPECT_TRUE(platform::environmentPath(kVariable).empty());
}

TEST_F(EnvironmentTest, TextIsUtf8AndAPathIsNative) {
    set(L"D:\\\u97F3\u6A02\\Caf\u00E9");
    EXPECT_EQ(platform::environmentText(kVariable), "D:\\\xE9\x9F\xB3\xE6\xA8\x82\\Caf\xC3\xA9");
    EXPECT_EQ(platform::environmentPath(kVariable), fs::path(L"D:\\\u97F3\u6A02\\Caf\u00E9"));
}

TEST_F(EnvironmentTest, AValueOfAnyLengthIsReadWhole) {
    const std::wstring value(30'000, L'x');
    set(value.c_str());
    EXPECT_EQ(platform::environmentPath(kVariable).wstring(), value);
    EXPECT_EQ(platform::environmentText(kVariable), std::string(value.size(), 'x'));
}

TEST(PlatformProcess, TheProgramPathNamesTheRunningTests) {
    const auto program = platform::programPath();
    EXPECT_TRUE(program.is_absolute());
    EXPECT_TRUE(fs::is_regular_file(program));
    EXPECT_EQ(program.stem(), fs::path("tests"));
}

TEST(PlatformProcess, TheTimeSinceTheProcessStartedGrowsWithTheClock) {
    const double before = platform::millisecondsSinceProcessStart();
    EXPECT_GT(before, 0.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_GE(platform::millisecondsSinceProcessStart() - before, 25.0);
}

TEST(PlatformFolders, TheDefaultDataFolderIsTheUsersOwn) {
    const auto folder = camel::defaultDataFolder();
    EXPECT_TRUE(folder.is_absolute());
    EXPECT_EQ(folder.filename(), fs::path("CamelPlayer"));
    EXPECT_EQ(camel::defaultDataFolderWithItsParentMade(), folder);
    EXPECT_TRUE(fs::is_directory(folder.parent_path()));
}

TEST(PlatformFolders, TheTemporaryFolderIsThere) {
    const auto folder = platform::temporaryFolder();
    EXPECT_TRUE(folder.is_absolute());
    EXPECT_TRUE(fs::is_directory(folder));
}

TEST(PlatformFolders, FoldersAreTheSameWhateverTheCaseAndAClosingSeparator) {
#if defined(_WIN32)
    EXPECT_TRUE(camel::sameFolder(L"C:\\Camel Data", L"c:\\camel data\\"));
    EXPECT_TRUE(camel::sameFolder(L"C:\\Camel Data\\Old\\..", L"C:/Camel Data"));
    EXPECT_FALSE(camel::sameFolder(L"C:\\Camel Data", L"C:\\Camel Data 2"));
#else
    EXPECT_TRUE(camel::sameFolder("/Camel Data", "/camel data/"));
    EXPECT_TRUE(camel::sameFolder("/Camel Data/Old/..", "/Camel Data"));
    EXPECT_FALSE(camel::sameFolder("/Camel Data", "/Camel Data 2"));
#endif
}

TEST(PlatformFolders, AFolderTheUserMayWriteInNeedsNoAdministratorAndIsLeftAsItWas) {
    const auto folder = testutil::tempDir() / "platform-writable";
    fs::remove_all(folder);
    fs::create_directories(folder);
    EXPECT_FALSE(platform::onlyAdministratorMayWriteIn(folder));
    EXPECT_TRUE(fs::is_empty(folder));
    EXPECT_FALSE(platform::onlyAdministratorMayWriteIn(folder / "missing"));
}
