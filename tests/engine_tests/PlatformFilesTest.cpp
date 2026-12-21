// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#include <wil/resource.h>
#endif

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "Common/platform/FileHandle.h"
#include "Common/platform/Files.h"
#include "Common/platform/Folders.h"
#include "Common/platform/Paths.h"
#include "Common/platform/SystemError.h"
#include "PlatformTestFolder.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

namespace {

using PlatformFiles = PlatformTestFolder;
using PlatformFileHandle = PlatformTestFolder;

using Stream = std::unique_ptr<std::FILE, decltype(&std::fclose)>;

#if defined(_WIN32)
wil::unique_hfile hold(const fs::path& file, DWORD share) {
    return wil::unique_hfile(CreateFileW(file.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr));
}
#endif

} // namespace

TEST_F(PlatformFiles, TheStateTellsAFileAFolderAndNothingApart) {
    write(folder() / "file", "x");
    EXPECT_TRUE(platform::stateOf(folder()).there);
    EXPECT_TRUE(platform::stateOf(folder()).folder);
    EXPECT_TRUE(platform::stateOf(folder() / "file").there);
    EXPECT_FALSE(platform::stateOf(folder() / "file").folder);
    const auto missing = platform::stateOf(folder() / "none");
    EXPECT_FALSE(missing.there);
    EXPECT_FALSE(missing.folder);
    EXPECT_TRUE(platform::meansMissing(missing.error));
    EXPECT_TRUE(platform::meansMissing(platform::stateOf(folder() / "none" / "below").error));
}

TEST_F(PlatformFiles, SizeAndTimeAreBytesAndUnixSeconds) {
    const auto file = folder() / L"\u97F3\u6A02.flac";
    write(file, "12345");
    const auto found = platform::sizeAndTimeOf(file);
    EXPECT_EQ(found.error, 0U);
    EXPECT_EQ(found.size, 5U);
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    EXPECT_NEAR(double(found.modifiedUnixSeconds), double(now), 60.0);
    EXPECT_TRUE(platform::meansMissing(platform::sizeAndTimeOf(folder() / "none").error));
}

TEST_F(PlatformFiles, AReplacedFileHoldsTheNewText) {
    write(folder() / "new", "new");
    write(folder() / "old", "old");
    EXPECT_EQ(platform::flushToDisk(folder() / "new"), std::nullopt);
    EXPECT_EQ(platform::replaceFileOnDisk(folder() / "new", folder() / "old"), std::nullopt);
    EXPECT_EQ(read(folder() / "old"), "new");
    EXPECT_FALSE(fs::exists(folder() / "new"));

    write(folder() / "newer", "newer");
    EXPECT_EQ(platform::replaceFile(folder() / "newer", folder() / "old"), std::nullopt);
    EXPECT_EQ(read(folder() / "old"), "newer");
}

#if defined(_WIN32)
TEST_F(PlatformFiles, AFileAnotherHandleHoldsIsNotReplacedAndSaysSo) {
    write(folder() / "new", "new");
    write(folder() / "old", "old");
    {
        const auto held = hold(folder() / "old", FILE_SHARE_READ);
        ASSERT_TRUE(held);
        for (const auto replace : {platform::replaceFile, platform::replaceFileOnDisk}) {
            const auto error = replace(folder() / "new", folder() / "old");
            ASSERT_TRUE(error);
            EXPECT_TRUE(platform::meansHeldByAnother(*error)) << *error;
        }
    }
    EXPECT_EQ(read(folder() / "old"), "old");
    EXPECT_EQ(read(folder() / "new"), "new");
    EXPECT_EQ(platform::replaceFile(folder() / "new", folder() / "old"), std::nullopt);
}
#endif

TEST_F(PlatformFiles, AMissingFileIsNeitherFlushedNorMoved) {
    EXPECT_TRUE(platform::meansMissing(platform::flushToDisk(folder() / "none").value_or(0)));
    EXPECT_TRUE(platform::meansMissing(platform::replaceFile(folder() / "none", folder() / "to").value_or(0)));
}

TEST_F(PlatformFiles, AMoveToAFreeNameNeverReplaces) {
    write(folder() / "first", "first");
    write(folder() / "second", "second");
    EXPECT_EQ(platform::moveToFreeName(folder() / "first", folder() / "kept"), std::nullopt);
    EXPECT_TRUE(platform::moveToFreeName(folder() / "second", folder() / "kept"));
    EXPECT_EQ(read(folder() / "kept"), "first");
    EXPECT_EQ(read(folder() / "second"), "second");
}

TEST_F(PlatformFiles, ACopyTellsItsProgressAndNeverReplaces) {
    const std::string text(3'000'000, 'x');
    write(folder() / "from", text);
    uint64_t last = 0;
    bool grows = true;
    const auto progress = [&](uint64_t copied) {
        grows = grows && copied >= last;
        last = copied;
    };
    EXPECT_EQ(platform::copyToNewFile(folder() / "from", folder() / "to", progress), std::nullopt);
    EXPECT_TRUE(grows);
    EXPECT_EQ(last, text.size());
    EXPECT_EQ(read(folder() / "to"), text);
    EXPECT_TRUE(platform::copyToNewFile(folder() / "from", folder() / "to", progress));
}

TEST_F(PlatformFiles, AStreamSeeksFromEachOrigin) {
    const auto file = folder() / L"Caf\u00E9.bin";
    {
        const Stream out(platform::openToWriteAnew(file), &std::fclose);
        ASSERT_TRUE(out);
        EXPECT_EQ(std::fwrite("0123456789", 1, 10, out.get()), 10U);
    }
    const Stream in(platform::openToRead(file), &std::fclose);
    ASSERT_TRUE(in);
    EXPECT_TRUE(platform::seekIn(in.get(), 4, SEEK_SET));
    EXPECT_EQ(std::fgetc(in.get()), '4');
    EXPECT_TRUE(platform::seekIn(in.get(), 2, SEEK_CUR));
    EXPECT_EQ(platform::positionIn(in.get()), 7);
    EXPECT_TRUE(platform::seekIn(in.get(), -1, SEEK_END));
    EXPECT_EQ(std::fgetc(in.get()), '9');
    EXPECT_FALSE(platform::seekIn(in.get(), -1, SEEK_SET));
    EXPECT_EQ(platform::openToRead(folder() / "none"), nullptr);
}

TEST_F(PlatformFiles, PiecesAreReadTogetherAndOnesPastTheEndAreNotWhole) {
    std::string text;
    for (int i = 0; i < 1000; i++) text += char('a' + i % 26);
    write(folder() / "file", text);
    std::vector<std::array<uint8_t, 4>> bytes(200);
    std::vector<platform::FilePiece> pieces;
    pieces.reserve(bytes.size());
    for (size_t i = 0; i < bytes.size(); i++) pieces.push_back({.offset = i * 4, .bytes = bytes[i]});
    pieces.back().offset = text.size() - 2;
    platform::readPiecesAtOnce(folder() / "file", pieces);
    for (size_t i = 0; i + 1 < pieces.size(); i++) {
        EXPECT_TRUE(pieces[i].readWhole) << i;
        EXPECT_EQ(std::string(bytes[i].begin(), bytes[i].end()), text.substr(i * 4, 4));
    }
    EXPECT_FALSE(pieces.back().readWhole);
    for (auto& piece : pieces) piece.readWhole = false;
    platform::readPiecesAtOnce(folder() / "none", pieces);
    for (const auto& piece : pieces) EXPECT_FALSE(piece.readWhole);
}

TEST_F(PlatformFiles, AFolderThatMayBeWrittenInIsLeftEmpty) {
    EXPECT_TRUE(platform::mayWriteIn(folder()));
    EXPECT_TRUE(fs::is_empty(folder()));
    EXPECT_FALSE(platform::mayWriteIn(folder() / "none"));
}

TEST_F(PlatformFileHandle, ReadsAtAnyOffsetAndStopsAtTheEnd) {
    write(folder() / "file", "0123456789");
    for (const auto purpose :
         {platform::OpenFor::Reading, platform::OpenFor::SequentialReading, platform::OpenFor::ScatteredReading}) {
        const platform::FileHandle file(folder() / "file", purpose);
        ASSERT_TRUE(file);
        EXPECT_EQ(file.error(), 0U);
        EXPECT_EQ(file.size(), 10U);
        std::array<char, 4> buffer{};
        EXPECT_EQ(file.readAt(3, buffer.data(), 4), 4U);
        EXPECT_EQ(std::string(buffer.data(), 4), "3456");
        EXPECT_EQ(file.read(buffer.data(), 4), 3U);
        EXPECT_EQ(std::string(buffer.data(), 3), "789");
        EXPECT_EQ(file.read(buffer.data(), 4), 0U);
        EXPECT_TRUE(file.seek(1));
        EXPECT_EQ(file.read(buffer.data(), 1), 1U);
        EXPECT_EQ(buffer[0], '1');
    }
}

TEST_F(PlatformFileHandle, AMissingFileKeepsItsError) {
    const platform::FileHandle file(folder() / "none", platform::OpenFor::Reading);
    EXPECT_FALSE(file);
    EXPECT_TRUE(platform::meansMissing(file.error()));
    EXPECT_EQ(file.size(), std::nullopt);
    EXPECT_EQ(file.finalPath(), std::nullopt);
}

#if defined(_WIN32)
TEST_F(PlatformFileHandle, AFileHeldWithoutSharingTellsAMomentaryHoldFromAMissingFile) {
    write(folder() / "file", "x");
    const auto held = hold(folder() / "file", 0);
    ASSERT_TRUE(held);
    const platform::FileHandle file(folder() / "file", platform::OpenFor::Reading);
    EXPECT_FALSE(file);
    EXPECT_TRUE(platform::meansHeldByAnother(file.error()));
    EXPECT_FALSE(platform::meansMissing(file.error()));
}
#endif

TEST_F(PlatformFileHandle, AnOpenFileMayStillBeRenamedAndDeleted) {
    write(folder() / "file", "x");
    const platform::FileHandle file(folder() / "file", platform::OpenFor::Reading);
    ASSERT_TRUE(file);
    std::error_code error;
    fs::rename(folder() / "file", folder() / "renamed", error);
    EXPECT_FALSE(error);
    EXPECT_TRUE(fs::remove(folder() / "renamed", error));
}

TEST_F(PlatformFileHandle, TheFinalPathIsSpelledAsOnDiskAndFollowsAJunctionUnlessItIsOpenedItself) {
    const auto target = folder() / L"Caf\u00E9 \u97F3\u6A02";
    fs::create_directories(target);
    ASSERT_TRUE(makeJunction(folder() / "link", target));
    const auto spelled = [](const platform::FileHandle& file) {
        return platform::usualSpelling(file.finalPath().value_or(fs::path())).filename();
    };
    EXPECT_EQ(spelled(platform::FileHandle(folder() / L"CAF\u00C9 \u97F3\u6A02", platform::OpenFor::Attributes)),
              target.filename());
    EXPECT_EQ(spelled(platform::FileHandle(folder() / "link", platform::OpenFor::Listing)), target.filename());
    EXPECT_EQ(spelled(platform::FileHandle(folder() / "link", platform::OpenFor::Listing, platform::Links::OpenedThemselves)),
              fs::path("link"));
}

#ifndef _WIN32
TEST_F(PlatformFileHandle, EachNameIsSpelledAsItsFolderListsIt) {
    const auto target = folder() / L"Caf\u00E9 \u97F3\u6A02" / "Disc";
    fs::create_directories(target);
    EXPECT_EQ(platform::spellingOnDisk(folder() / L"CAF\u00C9 \u97F3\u6A02" / "disc"), target);
    EXPECT_EQ(platform::spellingOnDisk(folder() / "missing"), folder() / "missing");
}
#endif

TEST_F(PlatformFileHandle, PathsLongerThanTheUsualLimitOpen) {
    fs::path deep = folder();
    while (deep.native().size() < 300) deep /= std::wstring(40, L'\u97F3');
    const auto opened = platform::pathOfAnyLength(deep / "file");
    fs::create_directories(opened.parent_path());
    write(opened, "deep");
    EXPECT_EQ(platform::FileHandle(opened, platform::OpenFor::Reading).size(), 4U);
    const Stream stream(platform::openToRead(deep / "file"), &std::fclose);
    ASSERT_TRUE(stream);
    EXPECT_EQ(std::fgetc(stream.get()), 'd');
    std::array<uint8_t, 4> bytes{};
    std::array pieces{platform::FilePiece{.offset = 0, .bytes = bytes}};
    platform::readPiecesAtOnce(deep / "file", pieces);
    EXPECT_TRUE(pieces[0].readWhole);
}

#if defined(_WIN32)
TEST(PlatformPathSpelling, TheExtendedAndUsualSpellingsTurnIntoEachOther) {
    const std::vector<std::pair<fs::path, fs::path>> spellings{
        {LR"(C:\Music\Caf)"
         L"\u00E9",
         LR"(\\?\C:\Music\Caf)"
         L"\u00E9"},
        {LR"(\\server\share\a)", LR"(\\?\UNC\server\share\a)"},
    };
    for (const auto& [usual, extended] : spellings) {
        EXPECT_EQ(platform::extendedSpelling(usual), extended);
        EXPECT_EQ(platform::extendedSpelling(extended), extended);
        EXPECT_EQ(platform::usualSpelling(extended), usual);
        EXPECT_EQ(platform::usualSpelling(usual), usual);
    }
    EXPECT_EQ(platform::usualSpelling(LR"(\\?\unc\server\share)"), fs::path(LR"(\\server\share)"));
}
#endif

TEST(PlatformSystemError, TheReasonsACallerTellsApartDoNotOverlap) {
#if defined(_WIN32)
    EXPECT_TRUE(platform::meansMissing(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(platform::meansMissing(ERROR_PATH_NOT_FOUND));
    EXPECT_TRUE(platform::meansAccessDenied(ERROR_ACCESS_DENIED));
    EXPECT_TRUE(platform::meansHeldByAnother(ERROR_SHARING_VIOLATION));
    EXPECT_TRUE(platform::meansHeldByAnother(ERROR_ACCESS_DENIED));
    for (const DWORD network : {ERROR_BAD_NETPATH, ERROR_NETNAME_DELETED, ERROR_BAD_NET_NAME, ERROR_NETWORK_UNREACHABLE}) {
        EXPECT_FALSE(platform::meansMissing(network)) << network;
        EXPECT_FALSE(platform::meansAccessDenied(network)) << network;
        EXPECT_FALSE(platform::meansHeldByAnother(network)) << network;
    }
#else
    EXPECT_TRUE(platform::meansMissing(ENOENT));
    EXPECT_TRUE(platform::meansMissing(ENOTDIR));
    EXPECT_TRUE(platform::meansAccessDenied(EACCES));
    EXPECT_TRUE(platform::meansHeldByAnother(EBUSY));
    for (const int network : {ENETDOWN, ENETUNREACH, EHOSTUNREACH, ESTALE}) {
        EXPECT_FALSE(platform::meansMissing(network)) << network;
        EXPECT_FALSE(platform::meansAccessDenied(network)) << network;
        EXPECT_FALSE(platform::meansHeldByAnother(network)) << network;
    }
#endif
}

TEST(PlatformSystemError, AMessageHasNoLineBreakAndAnUnknownErrorItsNumber) {
#if defined(_WIN32)
    const auto message = platform::systemMessage(ERROR_ACCESS_DENIED);
#else
    const auto message = platform::systemMessage(EACCES);
#endif
    ASSERT_FALSE(message.empty());
    EXPECT_EQ(message.find_first_of("\r\n"), std::string::npos);
    EXPECT_NE(message.back(), ' ');
    EXPECT_EQ(platform::systemMessage(0x2FFFFFFF), "error " + std::to_string(0x2FFFFFFF));
}
