// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdlib>
#endif

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/Console.h"
#include "Common/platform/Paths.h"
#include "Common/platform/Process.h"
#include "Common/platform/SystemInfo.h"
#include "Common/platform/TextEncoding.h"
#include "Common/platform/Xml.h"

namespace platform = camel::platform;

TEST(PlatformTextEncoding, Utf8IsToldFromOtherBytes) {
    EXPECT_TRUE(platform::isUtf8(""));
    EXPECT_TRUE(platform::isUtf8("plain"));
    EXPECT_TRUE(platform::isUtf8("\xE9\x9F\xB3"));
    EXPECT_FALSE(platform::isUtf8("Caf\xE9"));
    EXPECT_FALSE(platform::isUtf8("\xE9\x9F"));
}

TEST(PlatformTextEncoding, Utf16GoesToUtf8AndBack) {
    const std::u16string text = u"\u97F3 \xD834\xDD1E";
    const std::string utf8 = "\xE9\x9F\xB3 \xF0\x9D\x84\x9E";
    EXPECT_EQ(platform::utf8FromUtf16(text), utf8);
    EXPECT_EQ(platform::utf16FromUtf8(utf8), text);
    EXPECT_EQ(platform::utf8FromUtf16({}), "");
    EXPECT_EQ(platform::utf16FromUtf8({}), u"");
}

TEST(PlatformTextEncoding, OlderEncodingsBecomeUtf8) {
    EXPECT_EQ(platform::utf8FromDosEncoding("Caf\x82"), "Caf\xC3\xA9");
    EXPECT_EQ(platform::utf8FromDosEncoding(""), "");
    EXPECT_EQ(platform::utf8FromCodePage("\xAD\xB7", 950), "\xE9\xA2\xA8");
    EXPECT_EQ(platform::utf8FromCodePage("\xAD\xB7\xAD", 950), std::nullopt);
    EXPECT_EQ(platform::utf8FromSystemEncoding("plain"), "plain");
    EXPECT_EQ(platform::utf8FromSystemEncoding(""), "");
}

TEST(PlatformXml, ElementsKeepTheirTextAttributesAndChildren) {
    const auto root = platform::parseXml(
        R"(<?xml version="1.0"?><u:root xmlns:u="urn:x"><item id="7">a &amp; b<![CDATA[ <c>]]></item><empty/></u:root>)");
    ASSERT_TRUE(root);
    EXPECT_EQ(root->name, "root");
    ASSERT_EQ(root->children.size(), 2u);
    ASSERT_NE(root->child("item"), nullptr);
    EXPECT_EQ(root->child("item")->attributes.at("id"), "7");
    EXPECT_EQ(root->childText("item"), "a & b <c>");
    EXPECT_EQ(root->childText("empty"), "");
    EXPECT_EQ(root->child("missing"), nullptr);
    EXPECT_EQ(root->childText("missing"), "");
}

TEST(PlatformXml, DamagedAndDeeplyNestedTextIsRefused) {
    EXPECT_FALSE(platform::parseXml(""));
    EXPECT_FALSE(platform::parseXml("<a><b></a>"));
    EXPECT_FALSE(platform::parseXml("not xml"));
    std::string deep, close;
    for (int i = 0; i < 100; ++i) {
        deep += "<a>";
        close += "</a>";
    }
    EXPECT_FALSE(platform::parseXml(deep + close));
}

TEST(PlatformSystemInfo, TheSystemAndTheComputerAreNamed) {
    const auto system = platform::systemDescription();
#if defined(_WIN32)
    EXPECT_TRUE(system.starts_with("Windows 1")) << system;
#else
    EXPECT_TRUE(system.starts_with("macOS ")) << system;
#endif
    const auto build = system.find(", build ");
    ASSERT_NE(build, std::string::npos) << system;
    EXPECT_TRUE(std::isdigit(static_cast<unsigned char>(system[build + 8]))) << system;
    EXPECT_FALSE(platform::computerName().empty());
    EXPECT_TRUE(platform::isUtf8(platform::computerName()));
}

TEST(PlatformConsole, ArgumentsComeInUtf8AsTheProgramWasGivenThem) {
#if defined(_WIN32)
    if (GetEnvironmentVariableW(L"CAMELPLAYER_ARGUMENTS_TEST_CHILD", nullptr, 0)) {
#else
    if (getenv("CAMELPLAYER_ARGUMENTS_TEST_CHILD")) {
#endif
        for (const auto& argument : platform::programArguments()) std::printf("[%s]", argument.c_str());
        std::printf("[end]");
        std::fflush(stdout);
        return;
    }
#if defined(_WIN32)
    ASSERT_TRUE(SetEnvironmentVariableW(L"CAMELPLAYER_ARGUMENTS_TEST_CHILD", L"1"));
#else
    ASSERT_EQ(setenv("CAMELPLAYER_ARGUMENTS_TEST_CHILD", "1", 1), 0);
#endif
    const auto finished = platform::runForItsOutput(
        "\"" + camel::utf8Of(platform::programPath()) +
        "\" --gtest_filter=PlatformConsole.ArgumentsComeInUtf8AsTheProgramWasGivenThem \"two words\" *.cpp \xE9\x9F\xB3");
#if defined(_WIN32)
    SetEnvironmentVariableW(L"CAMELPLAYER_ARGUMENTS_TEST_CHILD", nullptr);
#else
    unsetenv("CAMELPLAYER_ARGUMENTS_TEST_CHILD");
#endif
    ASSERT_TRUE(finished);
    EXPECT_EQ(finished->exitCode, 0u);
    EXPECT_NE(finished->output.find("[two words][*.cpp][\xE9\x9F\xB3][end]"), std::string::npos) << finished->output;
}
