// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <filesystem>
#include <stdexcept>

#include "Common/platform/FileIdentity.h"
#include "PlatformTestFolder.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

using PlatformFileIdentity = PlatformTestFolder;

platform::FileVersion versionAt(const fs::path& path) {
    return platform::versionOf(platform::FileHandle(path, platform::OpenFor::Attributes, platform::Links::OpenedThemselves),
                               path);
}

} // namespace

TEST_F(PlatformFileIdentity, ARenamedFileKeepsItsWholeVersion) {
    write(folder() / "before", "text");
    const auto before = versionAt(folder() / "before");
    EXPECT_EQ(before.size, 4);
    EXPECT_FALSE(before.index.empty());
    EXPECT_NE(before.created, 0);
    fs::create_directories(folder() / L"\u97F3\u6A02");
    fs::rename(folder() / "before", folder() / L"\u97F3\u6A02" / L"Caf\u00E9");
    const auto after = versionAt(folder() / L"\u97F3\u6A02" / L"Caf\u00E9");
    EXPECT_TRUE(after == before);
    EXPECT_TRUE(after.sameFile(before));
}

TEST_F(PlatformFileIdentity, AnEditedFileIsTheSameFileInAnotherVersion) {
    write(folder() / "file", "text");
    const auto before = versionAt(folder() / "file");
    write(folder() / "file", "longer text");
    const auto after = versionAt(folder() / "file");
    EXPECT_FALSE(after == before);
    EXPECT_TRUE(after.sameFile(before));
}

TEST_F(PlatformFileIdentity, ACopyIsAnotherFile) {
    write(folder() / "file", "text");
    fs::copy_file(folder() / "file", folder() / "copy");
    EXPECT_FALSE(versionAt(folder() / "copy").sameFile(versionAt(folder() / "file")));
}

TEST_F(PlatformFileIdentity, AVersionFromBeforeCreationTimesMatchesByItsShortIndex) {
    write(folder() / "file", "text");
    const auto version = versionAt(folder() / "file");
    platform::FileVersion older;
    older.volume = version.volume;
    older.index = version.legacyIndex;
    EXPECT_TRUE(version.sameFile(older));
    older.index.front() ^= 1;
    EXPECT_FALSE(version.sameFile(older));
}

TEST_F(PlatformFileIdentity, AJunctionOpenedItselfHasNoIdentityAndIsNoFolder) {
    fs::create_directories(folder() / "target");
    ASSERT_TRUE(makeJunction(folder() / "link", folder() / "target"));
    EXPECT_THROW(versionAt(folder() / "link"), std::runtime_error);
    const auto isFolder = [&](const char* name, platform::Links links) {
        return platform::isFolderItself(platform::FileHandle(folder() / name, platform::OpenFor::Listing, links));
    };
    EXPECT_FALSE(isFolder("link", platform::Links::OpenedThemselves));
    EXPECT_TRUE(isFolder("link", platform::Links::Followed));
    EXPECT_TRUE(isFolder("target", platform::Links::OpenedThemselves));
}
