// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if !defined(_WIN32)
#include <sys/mman.h>
#endif

#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "Common/platform/CrashReports.h"
#include "Common/platform/Process.h"
#include "TestUtil.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

TEST(PlatformMemory, MemoryInUseCountsWhatTheProcessTakes) {
    constexpr size_t kBytes = size_t{64} << 20;
    const auto before = platform::processMemory();
    EXPECT_GT(before.privateBytes, 0u);
    EXPECT_GT(before.workingSet, 0u);
    EXPECT_GE(before.peakWorkingSet, before.workingSet);
#if defined(_WIN32)
    const std::vector<std::byte> taken(kBytes, std::byte{1});
    const auto with = platform::processMemory();
    EXPECT_GE(with.privateBytes, before.privateBytes + kBytes / 2);
    EXPECT_EQ(taken.back(), std::byte{1});
#else
    // The Mac's malloc keeps freed large blocks, still counted, and hands them out again: fresh pages are mapped instead.
    void* const taken = mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    ASSERT_NE(taken, MAP_FAILED);
    std::memset(taken, 1, kBytes);
    const auto with = platform::processMemory();
    EXPECT_GE(with.privateBytes, before.privateBytes + kBytes / 2);
    munmap(taken, kBytes);
#endif
}

TEST(PlatformCrashReports, AReportOfTheRunningProcessIsWrittenInTheFolderNamed) {
    const auto folder = testutil::tempDir() / "platform-crash-reports";
    fs::remove_all(folder);
    fs::create_directories(folder);
    platform::writeCrashReportsTo(folder, std::chrono::seconds(20));
    EXPECT_TRUE(fs::equivalent(platform::crashReportFolder(), folder));
    platform::writeReportOfRunningProcess("-contract");
    std::vector<fs::path> reports;
    for (const auto& entry : fs::directory_iterator(folder)) reports.push_back(entry.path());
    ASSERT_EQ(reports.size(), 1u);
    const auto name = reports.front().filename().string();
    EXPECT_TRUE(name.starts_with("crash-")) << name;
    EXPECT_NE(name.find("-contract"), std::string::npos) << name;
    EXPECT_GT(fs::file_size(reports.front()), 0u);
    fs::remove_all(folder);
}
