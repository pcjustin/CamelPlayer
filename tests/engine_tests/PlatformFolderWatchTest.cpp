// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

#include "Common/platform/FolderWatch.h"
#include "PlatformTestFolder.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

using PlatformFolderWatch = PlatformTestFolder;
using Kind = platform::FolderChangeKind;

std::optional<platform::FolderChanges> waitFor(platform::FolderWatch& watch) {
    for (int i = 0; i < 500; i++) {
        if (auto changes = watch.take()) return changes;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

bool sees(platform::FolderWatch& watch, const fs::path& path, Kind kind) {
    while (const auto changes = waitFor(watch)) {
        const bool named = std::ranges::any_of(
            changes->named, [&](const auto& change) { return change.pathInFolder == path && change.kind == kind; });
        if (!changes->canBeWatchedOn || !watch.start()) return false;
        if (named) return true;
    }
    return false;
}

} // namespace

TEST_F(PlatformFolderWatch, NothingIsToldBeforeAChange) {
    platform::FolderWatch watch(folder());
    EXPECT_FALSE(watch.started());
    EXPECT_FALSE(watch.take());
    EXPECT_TRUE(watch.start());
    EXPECT_TRUE(watch.started());
    EXPECT_FALSE(watch.take());
}

TEST_F(PlatformFolderWatch, ChangesAnywhereBelowAreNamedWithTheirKind) {
    const auto inner = fs::path(L"\u97F3\u6A02");
    fs::create_directories(folder() / inner);
    platform::FolderWatch watch(folder());
    ASSERT_TRUE(watch.start());
    write(folder() / inner / L"Caf\u00E9", "x");
    EXPECT_TRUE(sees(watch, inner / L"Caf\u00E9", Kind::Appeared));
    write(folder() / inner / L"Caf\u00E9", "longer");
    EXPECT_TRUE(sees(watch, inner / L"Caf\u00E9", Kind::Modified));
    fs::rename(folder() / inner / L"Caf\u00E9", folder() / "moved");
    EXPECT_TRUE(sees(watch, inner / L"Caf\u00E9", Kind::Gone));
    fs::rename(folder() / "moved", folder() / "renamed");
    EXPECT_TRUE(sees(watch, "renamed", Kind::Appeared));
    fs::remove(folder() / "renamed");
    EXPECT_TRUE(sees(watch, "renamed", Kind::Gone));
}

TEST_F(PlatformFolderWatch, MoreChangesThanAreKeptNameNothingAndTheWatchGoesOn) {
    platform::FolderWatch watch(folder());
    ASSERT_TRUE(watch.start());
    const auto namesANewFile = [&](const std::string& name) {
        for (int i = 0; i < 5; i++) {
            const auto file = name + std::to_string(i);
            write(folder() / file, "");
            if (sees(watch, file, Kind::Appeared)) return true;
        }
        return false;
    };
    EXPECT_TRUE(namesANewFile("first"));
    for (int i = 0; i < 1000; i++) write(folder() / (std::string(100, 'n') + std::to_string(i)), "");
    auto changes = waitFor(watch);
    while (changes && !changes->named.empty()) {
        ASSERT_TRUE(watch.start());
        changes = waitFor(watch);
    }
    ASSERT_TRUE(changes);
    EXPECT_TRUE(changes->canBeWatchedOn);
    EXPECT_FALSE(watch.started());
    ASSERT_TRUE(watch.start());
    EXPECT_TRUE(namesANewFile("after"));
}

TEST_F(PlatformFolderWatch, AMissingFolderCannotBeWatched) {
    platform::FolderWatch watch(folder() / "none");
    EXPECT_FALSE(watch.start());
    EXPECT_FALSE(watch.started());
    EXPECT_FALSE(watch.take());
}

TEST_F(PlatformFolderWatch, AWatchEndedWhileItWaitsLetsTheFolderGo) {
    const auto watched = folder() / "watched";
    fs::create_directories(watched);
    {
        platform::FolderWatch watch(watched);
        ASSERT_TRUE(watch.start());
    }
    std::error_code error;
    EXPECT_TRUE(fs::remove(watched, error));
    EXPECT_FALSE(fs::exists(watched));
}

#if defined(__APPLE__)
TEST_F(PlatformFolderWatch, TheStartupDiskNamesTheFilesAskedForAlone) {
    platform::FolderWatch watch("/");
    watch.wanted = [](const fs::path& path) { return path.extension() == ".camel-song"; };
    ASSERT_TRUE(watch.start());
    const auto inDisk = [&](const char* name) { return fs::canonical(folder()).relative_path() / name; };
    write(folder() / "cache", "x");
    fs::remove(folder() / "cache");
    write(folder() / "one.camel-song", "x");
    bool song = false, other = false;
    while (!song) {
        const auto changes = waitFor(watch);
        ASSERT_TRUE(changes);
        for (const auto& change : changes->named) {
            song |= change.pathInFolder == inDisk("one.camel-song") && change.kind == Kind::Appeared;
            other |= change.pathInFolder == inDisk("cache");
        }
        ASSERT_TRUE(watch.start());
    }
    EXPECT_FALSE(other);
}
#endif
