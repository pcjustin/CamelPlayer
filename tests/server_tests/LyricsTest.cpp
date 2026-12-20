// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <taglib/flacfile.h>
#include <taglib/id3v2tag.h>
#include <taglib/mp4file.h>
#include <taglib/mpegfile.h>
#include <taglib/synchronizedlyricsframe.h>
#include <taglib/tpropertymap.h>
#include <taglib/unsynchronizedlyricsframe.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "LameFixture.h"
#include "Server/Library/Lyrics.h"
#include "TestUtil.h"

using namespace camel::server;

namespace {

std::vector<std::string> texts(const Lyrics& lyrics) {
    std::vector<std::string> out;
    out.reserve(lyrics.lines.size());
    for (const auto& line : lyrics.lines) out.push_back(line.text);
    return out;
}

std::vector<uint32_t> times(const Lyrics& lyrics) {
    std::vector<uint32_t> out;
    out.reserve(lyrics.lines.size());
    for (const auto& line : lyrics.lines) out.push_back(line.ms.value_or(UINT32_MAX));
    return out;
}

std::filesystem::path freshDir(const char* name) {
    const auto dir = testutil::tempDir() / "lyrics" / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

std::filesystem::path flacIn(const std::filesystem::path& dir) {
    const auto file = dir / "track.flac";
    std::filesystem::copy_file(testutil::generatedFile({"lyrics-source", 44100, 16, 2, 0.2}), file);
    return file;
}

void tagFlac(const std::filesystem::path& file, const char* key, const std::string& value) {
    TagLib::FLAC::File tags(file.c_str());
    auto properties = tags.properties();
    properties.replace(key, TagLib::StringList(TagLib::String(value, TagLib::String::UTF8)));
    tags.setProperties(properties);
    ASSERT_TRUE(tags.save());
}

void writeLrc(const std::filesystem::path& file, const std::string& text) {
    std::ofstream(file, std::ios::binary) << text;
}

constexpr const char* kTranslated = "[by:someone]\n[00:00.80]Living in my own world\n[00:00.80]活在自己的世界裡\n"
                                    "[00:04.96]Didn't understand\n[00:04.96]卻殊不知\n";

} // namespace

TEST(LyricsTest, StampsMakeSyncedLinesInTimeOrder) {
    const auto lyrics = parseLrc("[00:12.50]second\n[00:01.2]first\n[01:02.345]third\n");
    EXPECT_TRUE(lyrics.synced);
    EXPECT_EQ(texts(lyrics), (std::vector<std::string>{"first", "second", "third"}));
    EXPECT_EQ(times(lyrics), (std::vector<uint32_t>{1200, 12500, 62345}));
}

TEST(LyricsTest, ALineWithSeveralStampsIsSungAtEach) {
    const auto lyrics = parseLrc("[00:10.00][00:30.00]chorus\n[00:20.00]verse\n");
    EXPECT_EQ(texts(lyrics), (std::vector<std::string>{"chorus", "verse", "chorus"}));
    EXPECT_EQ(times(lyrics), (std::vector<uint32_t>{10000, 20000, 30000}));
}

TEST(LyricsTest, LinesOfOneStampKeepTheirOrderAndIdTagsAreLeftOut) {
    const auto lyrics = parseLrc(kTranslated);
    EXPECT_EQ(texts(lyrics),
              (std::vector<std::string>{"Living in my own world", "活在自己的世界裡", "Didn't understand", "卻殊不知"}));
    EXPECT_EQ(times(lyrics), (std::vector<uint32_t>{800, 800, 4960, 4960}));
}

TEST(LyricsTest, TheOffsetMovesEveryLine) {
    EXPECT_EQ(times(parseLrc("[offset:+500]\n[00:02.00]a\n[00:00.20]b\n")), (std::vector<uint32_t>{0, 1500}));
    EXPECT_EQ(times(parseLrc("[offset:-250]\n[00:02.00]a\n")), (std::vector<uint32_t>{2250}));
}

TEST(LyricsTest, MalformedLinesAreSkippedAndTextWithoutStampsIsUnsynced) {
    const auto synced = parseLrc("[00:01.00]one\n[xx:yy]broken\nno stamp\n[00:61.00]bad seconds\n[00:02]two\n");
    EXPECT_EQ(texts(synced), (std::vector<std::string>{"one", "two"}));
    const auto plain = parseLrc("\xEF\xBB\xBFLine one\r\n\r\nLine two\r\n");
    EXPECT_FALSE(plain.synced);
    EXPECT_EQ(texts(plain), (std::vector<std::string>{"Line one", "Line two"}));
    EXPECT_TRUE(parseLrc("").lines.empty());
}

TEST(LyricsTest, TheLineAtAPositionIsTheFirstOfItsStamp) {
    const auto lyrics = parseLrc(kTranslated);
    EXPECT_FALSE(lyricLineAt(lyrics, 500).has_value());
    EXPECT_EQ(lyricLineAt(lyrics, 800), 0U);
    EXPECT_EQ(lyricLineAt(lyrics, 4000), 0U);
    EXPECT_EQ(lyricLineAt(lyrics, 4960), 2U);
    EXPECT_EQ(lyricLineAt(lyrics, 99000), 2U);
    EXPECT_FALSE(lyricLineAt(parseLrc("plain"), 1000).has_value());
}

TEST(LyricsTest, VorbisLyricsAndUnsyncedLyricsAreRead) {
    const auto dir = freshDir("vorbis");
    const auto file = flacIn(dir);
    tagFlac(file, "LYRICS", kTranslated);
    EXPECT_EQ(texts(readLyrics(file)).size(), 4U);
    const auto other = freshDir("vorbis-unsynced");
    const auto plain = flacIn(other);
    tagFlac(plain, "UNSYNCEDLYRICS", "Just words\nMore words");
    const auto lyrics = readLyrics(plain);
    EXPECT_FALSE(lyrics.synced);
    EXPECT_EQ(texts(lyrics), (std::vector<std::string>{"Just words", "More words"}));
}

TEST(LyricsTest, Id3UnsyncedAndSyncedFramesAreRead) {
    const auto dir = freshDir("id3");
    const auto file = dir / "track.mp3";
    testutil::writeMp3(file, std::vector<int32_t>(44100, 0), 44100, 16, 2, true);
    {
        TagLib::MPEG::File mp3(file.c_str());
        auto* uslt = new TagLib::ID3v2::UnsynchronizedLyricsFrame(TagLib::String::UTF8);
        uslt->setText(TagLib::String("Words alone", TagLib::String::UTF8));
        mp3.ID3v2Tag(true)->addFrame(uslt);
        ASSERT_TRUE(mp3.save());
    }
    EXPECT_EQ(texts(readLyrics(file)), (std::vector<std::string>{"Words alone"}));
    {
        TagLib::MPEG::File mp3(file.c_str());
        auto* sylt = new TagLib::ID3v2::SynchronizedLyricsFrame(TagLib::String::UTF8);
        sylt->setTimestampFormat(TagLib::ID3v2::SynchronizedLyricsFrame::AbsoluteMilliseconds);
        sylt->setSynchedText(
            {{3000, TagLib::String("later", TagLib::String::UTF8)}, {1000, TagLib::String("sooner", TagLib::String::UTF8)}});
        mp3.ID3v2Tag(true)->addFrame(sylt);
        ASSERT_TRUE(mp3.save());
    }
    const auto lyrics = readLyrics(file);
    EXPECT_TRUE(lyrics.synced); // synced over unsynced
    EXPECT_EQ(texts(lyrics), (std::vector<std::string>{"sooner", "later"}));
    EXPECT_EQ(times(lyrics), (std::vector<uint32_t>{1000, 3000}));
}

TEST(LyricsTest, Mp4LyricsAreRead) {
    const auto dir = freshDir("mp4");
    const auto file = dir / "track.m4a";
    testutil::copyFixture("alac-short.m4a", file);
    {
        TagLib::MP4::File m4a(file.c_str());
        auto properties = m4a.properties();
        properties.replace("LYRICS", TagLib::StringList(TagLib::String("[00:01.00]in an atom", TagLib::String::UTF8)));
        m4a.setProperties(properties);
        ASSERT_TRUE(m4a.save());
    }
    EXPECT_EQ(texts(readLyrics(file)), (std::vector<std::string>{"in an atom"}));
}

TEST(LyricsTest, ALrcBesideTheFileWinsOverEmbeddedOfTheSameKind) {
    const auto dir = freshDir("choice");
    const auto file = flacIn(dir);
    tagFlac(file, "LYRICS", "[00:01.00]embedded");
    writeLrc(dir / "track.lrc", "\xEF\xBB\xBF[00:01.00]from the lrc\n");
    EXPECT_EQ(texts(readLyrics(file)), (std::vector<std::string>{"from the lrc"}));
    writeLrc(dir / "track.lrc", "plain words in the lrc\n");
    EXPECT_EQ(texts(readLyrics(file)), (std::vector<std::string>{"embedded"})); // synced over unsynced
    std::filesystem::remove(dir / "track.lrc");
    tagFlac(file, "LYRICS", "");
    EXPECT_TRUE(readLyrics(file).lines.empty());
    EXPECT_TRUE(readLyrics(dir / "missing.flac").lines.empty());
}

TEST(LyricsTest, ALrcInUtf16IsReadInEitherByteOrder) {
    const auto dir = freshDir("utf16");
    const auto file = flacIn(dir);
    const std::u16string text = u"﻿[00:01.00]活在自己的世界裡\n";
    for (const bool bigEndian : {false, true}) {
        std::string bytes;
        for (const char16_t c : text) {
            const auto high = char(c >> 8), low = char(c & 0xFF);
            bytes += bigEndian ? high : low;
            bytes += bigEndian ? low : high;
        }
        writeLrc(dir / "track.lrc", bytes);
        EXPECT_EQ(texts(readLyrics(file)), (std::vector<std::string>{"活在自己的世界裡"})) << "big-endian " << bigEndian;
    }
}

// Read alike on every platform, whatever its language.
TEST(LyricsTest, ALegacyLrcIsReadInTheEncodingItLooksLike) {
    const auto dir = freshDir("legacy");
    const auto file = flacIn(dir);
    const struct {
        const char* name;
        std::string bytes;
        std::vector<std::string> lines;
    } files[] = {
        {"Big5",
         "[00:01.00]\xA4\xB5\xA4\xD1\xAA\xBA\xAD\xB7\xAB\xDC\xBB\xB4\n"
         "[00:02.00]\xA7\xDA\xAD\xCC\xAAu\xB5\xDB\xAA"
         "e\xC3\xE4\xBA"
         "C\xBA"
         "C\xA8\xAB\n"
         "[00:03.00]\xA8S\xA6\xB3\xA4H\xAA\xBE\xB9"
         "D\xA9\xFA\xA4\xD1\xA6"
         "b\xAD\xFE\xB8\xCC\n"
         "[00:04.00]\xA5u\xC5\xA5\xA8\xA3\xBB\xB7\xA4\xE8\xAA\xBA\xC4\xC1\xC1n\n",
         {"今天的風很輕", "我們沿著河邊慢慢走", "沒有人知道明天在哪裡", "只聽見遠方的鐘聲"}},
        {"Gbk",
         "[00:01.00]\xBD\xF1\xCC\xEC\xB5\xC4\xB7\xE7\xBA\xDC\xC7\xE1\n"
         "[00:02.00]\xCE\xD2\xC3\xC7\xD1\xD8\xD7\xC5\xBA\xD3\xB1\xDF\xC2\xFD\xC2\xFD\xD7\xDF\n"
         "[00:03.00]\xC3\xBB\xD3\xD0\xC8\xCB\xD6\xAA\xB5\xC0\xC3\xF7\xCC\xEC\xD4\xDA\xC4\xC4\xC0\xEF\n"
         "[00:04.00]\xD6\xBB\xCC\xFD\xBC\xFB\xD4\xB6\xB7\xBD\xB5\xC4\xD6\xD3\xC9\xF9\n",
         {"今天的风很轻", "我们沿着河边慢慢走", "没有人知道明天在哪里", "只听见远方的钟声"}},
        {"ShiftJis",
         "[00:01.00]\x8D\xA1\x93\xFA\x82\xCD\x95\x97\x82\xAA\x82\xE2\x82\xB3\x82\xB5\x82\xA2\n"
         "[00:02.00]\x90\xEC\x82\xCC\x82\xBB\x82\xCE\x82\xF0\x82\xE4\x82\xC1\x82\xAD\x82\xE8\x95\xE0\x82\xAD\n"
         "[00:03.00]\x82\xA0\x82\xB5\x82\xBD\x82\xCC\x82\xB1\x82\xC6\x82\xCD\x92N\x82\xE0\x92m\x82\xE7\x82\xC8\x82\xA2\n"
         "[00:04.00]\x89\x93\x82\xAD\x82\xC5\x8F\xE0\x82\xAA\x96\xC2\x82\xC1\x82\xC4\x82\xA2\x82\xE9\n",
         {"今日は風がやさしい", "川のそばをゆっくり歩く", "あしたのことは誰も知らない", "遠くで鐘が鳴っている"}},
        {"Korean",
         "[00:01.00]\xBF\xC0\xB4\xC3\xC0\xBA \xB9\xD9\xB6\xF7\xC0\xCC \xBA\xCE\xB5\xE5\xB7\xB4\xB4\xD9\n"
         "[00:02.00]\xBF\xEC\xB8\xAE\xB4\xC2 \xB0\xAD\xB0\xA1\xB8\xA6 \xC3\xB5\xC3\xB5\xC8\xF7 \xB0\xC8\xB4\xC2\xB4\xD9\n"
         "[00:03.00]\xB3\xBB\xC0\xCF\xC0\xBA \xBE\xC6\xB9\xAB\xB5\xB5 \xB8\xF0\xB8\xA5\xB4\xD9\n"
         "[00:04.00]\xB8\xD6\xB8\xAE\xBC\xAD \xC1\xBE\xBC\xD2\xB8\xAE\xB0\xA1 \xB5\xE9\xB8\xB0\xB4\xD9\n",
         {"오늘은 바람이 부드럽다", "우리는 강가를 천천히 걷는다", "내일은 아무도 모른다", "멀리서 종소리가 들린다"}},
        {"Latin",
         "[00:01.00]Le vent est tr\xE8s l\xE9ger aujourd'hui\n"
         "[00:02.00]Nous marchons pr\xE8s de la rivi\xE8re\n"
         "[00:03.00]Personne ne sait o\xF9 sera demain\n"
         "[00:04.00]On entend les cloches l\xE0-bas\n",
         {"Le vent est très léger aujourd'hui", "Nous marchons près de la rivière", "Personne ne sait où sera demain",
          "On entend les cloches là-bas"}},
        {"TooShort",
         "[00:01.00]\xA4\xB5\xA4\xD1\xAA\xBA\xAD\xB7\n"
         "[00:02.00]\xA9\xFA\xA4\xD1\xA8\xA3\n",
         {"今天的風", "明天見"}},
        {"LatinTooShort", "[00:01.00]Caf\xE9\n", {"Café"}},
    };
    for (const auto& [name, bytes, lines] : files) {
        writeLrc(dir / "track.lrc", bytes);
        EXPECT_EQ(texts(readLyrics(file)), lines) << name;
    }
}
