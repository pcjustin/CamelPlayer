// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "Common/platform/Storage.h"
#include "PlatformTestFolder.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

using PlatformStorage = PlatformTestFolder;

} // namespace

TEST_F(PlatformStorage, ASharePathIsOnTheNetworkAndThisFolderIsNot) {
#if defined(_WIN32)
    for (const auto* path : {LR"(\\server\share\a)", LR"(\\?\UNC\server\share\a)", LR"(\\?\unc\server\share\a)"}) {
        EXPECT_TRUE(platform::isOnNetwork(path));
        EXPECT_TRUE(platform::isSpelledOnNetwork(path));
    }
#endif
    EXPECT_FALSE(platform::isOnNetwork(folder()));
    EXPECT_FALSE(platform::isSpelledOnNetwork(folder()));
#if defined(_WIN32)
    EXPECT_FALSE(platform::isSpelledOnNetwork(LR"(\\?\)" + folder().wstring()));
#endif
}

TEST_F(PlatformStorage, TheServerOfAShareIsInLowerCaseAndALocalPathHasNone) {
#if defined(_WIN32)
    EXPECT_EQ(platform::networkServerOf(LR"(\\SERVER\Share\a)"), fs::path(LR"(\\server)"));
    EXPECT_EQ(platform::networkServerOf(LR"(\\?\UNC\SERVER\Share\a)"), fs::path(LR"(\\server)"));
#endif
    EXPECT_TRUE(platform::networkServerOf(folder()).empty());
}

TEST_F(PlatformStorage, TheIdentityIsTheShareOrTheVolume) {
#if defined(_WIN32)
    EXPECT_EQ(platform::storageIdentity(LR"(\\SERVER\Share\a\b)"), R"(\\server\share)");
    EXPECT_EQ(platform::storageIdentity(LR"(\\?\UNC\SERVER\Share\other)"), R"(\\server\share)");
    EXPECT_EQ(platform::storageIdentity(LR"(\\server)"), "");
#endif
    const auto here = platform::storageIdentity(folder());
    EXPECT_FALSE(here.empty());
    EXPECT_EQ(platform::storageIdentity(folder() / L"\u97F3\u6A02"), here);
#if defined(_WIN32)
    EXPECT_EQ(platform::storageIdentity(LR"(\\?\)" + folder().wstring()), here);
#endif
}

TEST_F(PlatformStorage, TheReadRateOfAFileIsMeasuredAndAMissingFileHasNone) {
    constexpr uint64_t kBytes = uint64_t{2} * 1024 * 1024;
    write(folder() / "file", std::string(kBytes, 'x'));
    const auto rate = platform::uncachedBytesPerSecond(folder() / "file", 100, kBytes / 2);
    ASSERT_TRUE(rate);
    EXPECT_GT(*rate, 0.0);
    EXPECT_FALSE(platform::uncachedBytesPerSecond(folder() / "none", 0, kBytes));
}

TEST_F(PlatformStorage, AFileDroppedFromTheCacheReadsTheSame) {
    const std::string content(300'000, 'x');
    write(folder() / "file", content);
    platform::dropFromCache(folder() / "file");
    std::ifstream in(folder() / "file", std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), content);
    platform::dropFromCache(folder() / "none");
}
