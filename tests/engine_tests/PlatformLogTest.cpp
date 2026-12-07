// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "Common/platform/LocalTime.h"
#include "Common/platform/LogOutput.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Threads.h"
#include "Common/util/Log.h"
#include "TestUtil.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

std::string contentOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

fs::path emptyFolder(const char* name) {
    const auto folder = testutil::tempDir() / name;
    fs::remove_all(folder);
    fs::create_directories(folder);
    return folder;
}

int64_t minutesSince1970(const platform::LocalTime& t) {
    using namespace std::chrono;
    const sys_days day = year_month_day(year(int(t.year)), month(t.month), std::chrono::day(t.day));
    return duration_cast<minutes>(day.time_since_epoch()).count() + int64_t(t.hour) * 60 + t.minute;
}

} // namespace

TEST(PlatformLocalTime, TheLocalTimeIsUtcAndItsOffset) {
    using namespace std::chrono;
    const auto utc = duration_cast<minutes>(system_clock::now().time_since_epoch()).count();
    const auto t = platform::localTime();
    EXPECT_NEAR(double(minutesSince1970(t)), double(utc + platform::utcOffsetMinutes()), 1.0);
    EXPECT_LT(t.second, 61u);
    EXPECT_LT(t.millisecond, 1000u);
}

TEST(PlatformLogOutput, AnOpenLogIsAppendedToWhileAnotherReaderAndWriterHoldIt) {
    const auto file = emptyFolder("platform-log") / fs::path(L"\u97F3\u6A02.log");
    std::ofstream(file, std::ios::binary) << "before\n";
    std::FILE* first = platform::openToAppendWhileOthersRead(file);
    ASSERT_NE(first, nullptr);
    std::FILE* second = platform::openToAppendWhileOthersRead(file);
    ASSERT_NE(second, nullptr);
    std::fputs("first", first);
    std::fflush(first);
    EXPECT_EQ(contentOf(file), "before\nfirst");
    std::fputs("second", second);
    std::fclose(second);
    std::fclose(first);
    EXPECT_EQ(contentOf(file), "before\nfirstsecond");
}

TEST(PlatformLogOutput, AFileInAMissingFolderIsNotOpened) {
    EXPECT_EQ(platform::openToAppendWhileOthersRead(emptyFolder("platform-log-missing") / "none" / "a.log"), nullptr);
}

TEST(PlatformLogOutput, ALineForTheDebuggerIsTakenWithoutOne) {
    EXPECT_NO_FATAL_FAILURE(platform::writeToDebugger("platform log test\n"));
}

TEST(PlatformLog, APrefixInUtf8NamesTheFileAndEachLineCarriesItsThread) {
    const auto folder = emptyFolder("platform-log-prefix");
    camel::log::init(folder, "\xE9\x9F\xB3");
    camel::log::info("marker");
    camel::log::init(testutil::tempDir() / "log-after-tests", "test");
    const auto files = fs::directory_iterator(folder);
    ASSERT_NE(files, fs::directory_iterator());
    EXPECT_TRUE(camel::utf8Of(files->path().filename()).starts_with("\xE9\x9F\xB3-"));
    EXPECT_NE(contentOf(files->path()).find("[info] (" + std::to_string(platform::threadId()) + ") marker"), std::string::npos);
}

TEST(PlatformThreads, EachRunningThreadHasAnIdOfItsOwn) {
    const auto own = platform::threadId();
    EXPECT_EQ(platform::threadId(), own);
    uint32_t other = own;
    std::thread([&] { other = platform::threadId(); }).join();
    EXPECT_NE(other, own);
}
