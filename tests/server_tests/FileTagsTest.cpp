// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Library/FileTags.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <set>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "Common/platform/Paths.h"
#include "Engine/decode/FormatProbe.h"
#include "Server/Library/LibraryScanner.h"
#include "TagLibTags.h"
#include "TestUtil.h"

namespace {

using camel::audio::AudioFormat;
using testutil::fixtureFile;

std::string shown(const std::optional<camel::server::FileTags>& read) {
    if (!read) return "unreadable\n";
    std::ostringstream text;
    for (const auto& [key, values] : read->properties) {
        text << "P " << key;
        for (const auto& value : values) text << " | " << value;
        text << '\n';
    }
    for (const auto& section : read->sections) {
        text << "S " << section.format << '\n';
        for (const auto& tag : section.tags) {
            text << "  " << tag.key << " -> " << tag.field;
            for (const auto& value : tag.values) text << " | " << value;
            text << '\n';
        }
    }
    text << "picture " << read->picture << '\n';
    for (const auto& picture : read->pictures) {
        uint64_t hash = 1469598103934665603ULL;
        for (const auto byte : picture.bytes) hash = (hash ^ byte) * 1099511628211ULL;
        text << "PIC " << (picture.type ? int(*picture.type) : -1) << ' ' << picture.bytes.size() << ' ' << hash << '\n';
    }
    for (const auto& lyrics : read->timedLyrics) {
        text << "SYLT " << lyrics.inMilliseconds << '\n';
        for (const auto& [time, line] : lyrics.lines) text << "  " << time << ' ' << line << '\n';
    }
    return text.str();
}

std::string escaped(const std::string& line) {
    std::string out;
    char hex[8];
    for (const unsigned char byte : line.substr(0, 600)) {
        if (byte >= 32 && byte != 127) {
            out += char(byte);
        } else {
            std::snprintf(hex, sizeof(hex), "\\x%02X", byte);
            out += hex;
        }
    }
    return out;
}

std::string firstDifferences(const std::string& tagLib, const std::string& own) {
    std::istringstream a(tagLib), b(own);
    std::string out;
    int listed = 0;
    for (std::string x, y; listed < 6;) {
        const bool more = bool(std::getline(a, x)), moreOwn = bool(std::getline(b, y));
        if (!more && !moreOwn) break;
        if (!more) x = "<end>";
        if (!moreOwn) y = "<end>";
        if (x == y) continue;
        out += "   TagLib " + escaped(x) + "\n   reader " + escaped(y) + "\n";
        ++listed;
    }
    return out;
}

std::string differences(const std::filesystem::path& path, AudioFormat format) {
    const auto tagLib = shown(taglibtags::read(path, format));
    std::string own;
    try {
        own = shown(camel::server::readFileTags(path, format, true));
    } catch (const std::exception& e) {
        own = std::string("threw ") + e.what() + "\n";
    }
    return tagLib == own ? std::string{} : firstDifferences(tagLib, own);
}

const std::set<std::string> kReadAnotherWayThanTagLib = {
    "flac-c4-c6.flac",         "mp3-c1-basic2.mp3",     "mp3-c1-exthdr3.mp3",    "mp3-c1-grouped3.mp3", "mp3-c1-unsync3.mp3",
    "mp3-c2-all22.mp3",        "mp3-c2-apic.mp3",       "mp3-c2-unsync4tag.mp3", "mp3-c3-short22.mp3",  "mp3-c3-u4_both.mp3",
    "mp3-c3-u4_frameonly.mp3", "mp3-c3-u4_tagonly.mp3", "mp3-c3-z3grp.mp3",      "mp3-c3-z4.mp3"};

std::filesystem::path folderGiven() {
#if defined(_WIN32)
    wchar_t folder[1024]{};
    const DWORD length = GetEnvironmentVariableW(L"CAMEL_TAGS_FOLDER", folder, DWORD(std::size(folder)));
    return std::wstring(folder, length < std::size(folder) ? length : 0);
#else
    const char* folder = std::getenv("CAMEL_TAGS_FOLDER");
    return folder ? folder : "";
#endif
}

} // namespace

TEST(FileTags, AgreeWithTagLibOnEveryFixture) {
    size_t compared = 0;
    for (const auto& entry : std::filesystem::directory_iterator(fixtureFile(""))) {
        AudioFormat format{};
        try {
            format = camel::server::readLibraryStream(entry.path()).format;
        } catch (const std::exception&) {
            continue;
        }
        ++compared;
        EXPECT_EQ(differences(entry.path(), format), "") << entry.path().filename();
    }
    EXPECT_GT(compared, 20U);
}

TEST(FileTags, AgreeWithTagLibOnTheCraftedCases) {
    const auto cases =
        fixtureFile("x").parent_path().parent_path().parent_path() / "rust" / "camel_codecs" / "fuzz" / "seeds" / "tags";
    size_t compared = 0;
    std::set<std::string> different;
    for (const auto& entry : std::filesystem::directory_iterator(cases)) {
        const auto name = entry.path().filename().string();
        AudioFormat format{};
        ASSERT_TRUE(camel::audio::formatFromId(name.substr(0, name.find('-')), format)) << name;
        ++compared;
        const auto found = differences(entry.path(), format);
        if (found.empty()) continue;
        different.insert(name);
        EXPECT_TRUE(kReadAnotherWayThanTagLib.contains(name)) << name << '\n' << found;
    }
    EXPECT_GT(compared, 300U);
    EXPECT_EQ(different, kReadAnotherWayThanTagLib);
}

TEST(FileTags, AgreeWithTagLibInTheFolderGiven) {
    const auto folder = folderGiven();
    if (folder.empty()) GTEST_SKIP();
    uint64_t files = 0, different = 0;
    std::error_code failed;
    for (std::filesystem::recursive_directory_iterator at(folder, failed), end; at != end; at.increment(failed)) {
        if (failed || !at->is_regular_file(failed)) continue;
        AudioFormat format{};
        try {
            format = camel::server::readLibraryStream(at->path()).format;
        } catch (const std::exception&) {
            continue;
        }
        const auto found = differences(at->path(), format);
        ++files;
        different += found.empty() ? 0 : 1;
        std::printf("%s %s %s\n%s", found.empty() ? "same" : "different", camel::audio::formatId(format),
                    camel::utf8Of(at->path()).c_str(), found.c_str());
    }
    std::printf("files %llu different %llu\n", static_cast<unsigned long long>(files),
                static_cast<unsigned long long>(different));
    EXPECT_EQ(different, 0U);
}
