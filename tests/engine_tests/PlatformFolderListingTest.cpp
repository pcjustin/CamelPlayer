// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#include <algorithm>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "Common/platform/BrowsableFolders.h"
#include "Common/platform/FolderListing.h"
#include "Common/platform/Paths.h"
#include "PlatformTestFolder.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

class PlatformFolderListing : public PlatformTestFolder {
protected:
    void makeFolderFileAndJunction() const {
        fs::create_directories(folder() / "folder");
        write(folder() / L"\u97F3\u6A02.flac", "12345");
        ASSERT_TRUE(makeJunction(folder() / "link", folder() / "folder"));
    }
};

using PlatformBrowsableFolders = PlatformTestFolder;

using Entries = std::map<fs::path, platform::FolderEntry>;

Entries byName(const std::vector<platform::FolderEntry>& entries) {
    Entries out;
    for (const auto& entry : entries) out.emplace(entry.name, entry);
    return out;
}

void expectFolderFileAndJunction(const Entries& entries) {
    ASSERT_EQ(entries.size(), 3U) << "neither the folder itself nor its parent";
    EXPECT_TRUE(entries.at("folder").folder);
    EXPECT_FALSE(entries.at("folder").link);
    EXPECT_TRUE(entries.at("link").link);
    EXPECT_FALSE(entries.at(L"\u97F3\u6A02.flac").folder);
    EXPECT_FALSE(entries.at(L"\u97F3\u6A02.flac").link);
    for (const auto& [name, entry] : entries) EXPECT_FALSE(entry.onlineOnly) << camel::utf8Of(name);
}

std::vector<std::string> namesOf(const std::vector<platform::BrowsableFolder>& folders) {
    std::vector<std::string> names;
    names.reserve(folders.size());
    for (const auto& folder : folders) names.push_back(folder.name);
    return names;
}

} // namespace

TEST_F(PlatformFolderListing, AListingTellsFilesFoldersAndLinksApart) {
    makeFolderFileAndJunction();
    std::vector<platform::FolderEntry> entries;
    const auto result = platform::listFolder(folder(), [&](platform::FolderEntry& entry) {
        entries.push_back(entry);
        return true;
    });
    EXPECT_EQ(result.end, platform::ListingEnd::Whole);
    expectFolderFileAndJunction(byName(entries));
}

TEST_F(PlatformFolderListing, AListingWithVersionsGivesThoseOfTheFiles) {
    makeFolderFileAndJunction();
    const auto entries =
        platform::entriesWithVersions(platform::FileHandle(folder(), platform::OpenFor::Listing), [] { return false; });
    ASSERT_TRUE(entries);
    const auto named = byName(*entries);
    expectFolderFileAndJunction(named);
    EXPECT_FALSE(named.at("folder").version);
    EXPECT_FALSE(named.at("link").version);
    const auto file = folder() / L"\u97F3\u6A02.flac";
    const auto direct = platform::versionOf(platform::FileHandle(file, platform::OpenFor::Attributes), file);
    const auto listed = named.at(file.filename()).version;
    ASSERT_TRUE(listed);
    EXPECT_EQ(listed->size, direct.size);
    EXPECT_EQ(listed->mtime, direct.mtime);
    EXPECT_EQ(listed->created, direct.created);
    EXPECT_EQ(listed->volume, direct.volume);
    EXPECT_EQ(listed->legacyIndex, direct.legacyIndex);
}

TEST_F(PlatformFolderListing, ManyEntriesAreAllListed) {
    constexpr size_t kFiles = 700;
    for (size_t i = 0; i < kFiles; i++) write(folder() / (std::string(100, 'n') + std::to_string(i)), "");
    const auto entries =
        platform::entriesWithVersions(platform::FileHandle(folder(), platform::OpenFor::Listing), [] { return false; });
    ASSERT_TRUE(entries);
    EXPECT_EQ(byName(*entries).size(), kFiles);
}

TEST_F(PlatformFolderListing, AListingStopsWhenAsked) {
    makeFolderFileAndJunction();
    size_t seen = 0;
    const auto result = platform::listFolder(folder(), [&](platform::FolderEntry&) { return ++seen < 2; });
    EXPECT_EQ(result.end, platform::ListingEnd::Stopped);
    EXPECT_EQ(seen, 2U);
    EXPECT_FALSE(platform::entriesWithVersions(platform::FileHandle(folder(), platform::OpenFor::Listing), [] { return true; }));
}

TEST_F(PlatformFolderListing, AnEmptyFolderIsWholeAndAMissingOneRefused) {
    const auto none = [](platform::FolderEntry&) { return true; };
    EXPECT_EQ(platform::listFolder(folder(), none).end, platform::ListingEnd::Whole);
    const auto missing = platform::listFolder(folder() / "none", none);
    EXPECT_EQ(missing.end, platform::ListingEnd::Refused);
    EXPECT_TRUE(platform::meansMissing(missing.error));
}

TEST_F(PlatformFolderListing, AJunctionOpenedItselfHasNoListingWithVersions) {
    makeFolderFileAndJunction();
    const platform::FileHandle link(folder() / "link", platform::OpenFor::Listing, platform::Links::OpenedThemselves);
    ASSERT_TRUE(link);
    EXPECT_FALSE(platform::entriesWithVersions(link, [] { return false; }));
}

TEST_F(PlatformBrowsableFolders, OnlyShownFoldersAreListed) {
    for (const auto* name : {L"Disc 10", L"Disc 2", L"\u97F3\u6A02", L"hidden"}) fs::create_directories(folder() / name);
    write(folder() / "file", "x");
#if defined(_WIN32)
    ASSERT_TRUE(SetFileAttributesW((folder() / "hidden").c_str(), FILE_ATTRIBUTE_HIDDEN));
#else
    ASSERT_EQ(chflags((folder() / "hidden").c_str(), UF_HIDDEN), 0);
#endif
    auto found = platform::shownFoldersIn(folder());
    std::ranges::sort(found, platform::isBeforeInNameOrder, &platform::BrowsableFolder::name);
#if defined(_WIN32)
    EXPECT_EQ(namesOf(found), (std::vector<std::string>{"Disc 2", "Disc 10", "\xE9\x9F\xB3\xE6\xA8\x82"}));
    EXPECT_EQ(found.front().path, folder() / "Disc 2");
#else
    auto names = namesOf(found);
    EXPECT_EQ(std::erase(names, "\xE9\x9F\xB3\xE6\xA8\x82"), 1U);
    ASSERT_EQ(names, (std::vector<std::string>{"Disc 2", "Disc 10"}));
    EXPECT_EQ(std::ranges::find(found, "Disc 2", &platform::BrowsableFolder::name)->path, folder() / "Disc 2");
#endif
    EXPECT_THROW(platform::shownFoldersIn(folder() / "none"), std::runtime_error);
}

TEST_F(PlatformBrowsableFolders, TheDrivesIncludeTheOneTheTestsRunOn) {
    const auto drives = platform::drives();
    const auto here = std::ranges::find(drives, folder().root_path(), &platform::BrowsableFolder::path);
    ASSERT_NE(here, drives.end());
    EXPECT_NE(here->name.find(camel::utf8Of(folder().root_name())), std::string::npos);
}

#if defined(_WIN32)
TEST(PlatformComputerNames, OnlyAComputerAloneNamesOne) {
    EXPECT_TRUE(platform::namesComputer(LR"(\\server)"));
    EXPECT_FALSE(platform::namesComputer(LR"(\\server\share)"));
    EXPECT_FALSE(platform::namesComputer(LR"(\\)"));
    EXPECT_FALSE(platform::namesComputer(LR"(C:\)"));
}
#endif
