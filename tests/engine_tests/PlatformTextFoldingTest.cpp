// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <string>

#include "Common/platform/TextFolding.h"
#include "Common/util/AsciiCase.h"

namespace fs = std::filesystem;
namespace platform = camel::platform;

TEST(PlatformTextFolding, LowerCaseCoversEveryScriptAndKeepsTheLength) {
    EXPECT_EQ(platform::lowercased(u"CAF\u00C9 \u0410\u0392 \uFF21 \u97F3"), u"caf\u00E9 \u0430\u03B2 \uFF41 \u97F3");
    EXPECT_EQ(platform::lowercased(std::u16string(u"\u0130\u1E9E\u00DF")).size(), 3U);
    EXPECT_EQ(platform::lowercased(std::string("CAF\xC3\x89")), "caf\xC3\xA9");
    EXPECT_EQ(platform::lowercased(std::string()), "");
    EXPECT_EQ(platform::lowercasedPath(L"C:\\Caf\u00C9"), fs::path(L"c:\\caf\u00E9"));
}

TEST(PlatformTextFolding, LowerCaseDoesNotFollowTheLanguageOfTheUser) {
    EXPECT_EQ(platform::lowercased(u"TITLE I"), u"title i");
}

TEST(PlatformTextFolding, KatakanaBecomesHiraganaAndNothingElseChanges) {
    EXPECT_EQ(platform::katakanaAsHiragana(u"\u30AB\u30BF\u30AB\u30CA Abc \u97F3"), u"\u304B\u305F\u304B\u306A Abc \u97F3");
    EXPECT_EQ(platform::katakanaAsHiragana(u""), u"");
}

TEST(PlatformTextFolding, CompatibilityFormsAreComposedAndBrokenTextIsRefused) {
    EXPECT_EQ(platform::normalizedKc(u"\uFF21\uFF11 e\u0301 \uFF76\uFF9E"), u"A1 \u00E9 \u30AC");
    EXPECT_EQ(platform::normalizedKc(u""), u"");
    const std::u16string unpaired{u'a', char16_t(0xD800), u'b'};
    EXPECT_EQ(platform::normalizedKc(unpaired), std::nullopt);
}

TEST(PlatformTextFolding, TextThatGrowsALotIsNormalizedWhole) {
    const std::u16string ligatures(500, u'\uFDFA');
    const auto expanded = platform::normalizedKc(ligatures);
    ASSERT_TRUE(expanded);
    EXPECT_EQ(expanded->size(), ligatures.size() * 18);
}

TEST(PlatformTextFolding, PathsAreTheSameWhateverTheirCase) {
    EXPECT_TRUE(platform::sameIgnoringCase(L"C:\\CAF\u00C9", L"c:\\caf\u00E9"));
    EXPECT_FALSE(platform::sameIgnoringCase(L"C:\\CAF\u00C9", L"c:\\cafe"));
    EXPECT_FALSE(platform::sameIgnoringCase(L"a", L"ab"));
}

TEST(PlatformTextFolding, TheAsciiComparisonsLeaveOtherLettersAlone) {
    EXPECT_TRUE(camel::sameIgnoringAsciiCase("ABC.Flac", "abc.fLAC"));
    EXPECT_FALSE(camel::sameIgnoringAsciiCase(L"\u00C9", L"\u00E9"));
    EXPECT_FALSE(camel::sameIgnoringAsciiCase("abc", "abcd"));
    EXPECT_TRUE(camel::startsIgnoringAsciiCase("C:/Music/a", "c:/music"));
    EXPECT_FALSE(camel::startsIgnoringAsciiCase("c:/mus", "c:/music"));
}
