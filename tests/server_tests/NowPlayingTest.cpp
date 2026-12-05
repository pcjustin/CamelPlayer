// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "Common/settings/Settings.h"
#include "ControlPoint/NowPlaying.h"
#include "Server/Api/ServerApi.h"
#include "Server/Playback/QueuePolicy.h"

using camel::audio::AudioFormat;
using camel::audio::SourceInfo;
using camel::server::QueueEntry;
using camel::server::QueuePolicy;
using camel::server::QueueSnapshot;
using camel::server::RepeatMode;
using camel::server::TrackSource;
using ui::NowPlayingBackdrop;
using ui::NowPlayingLayout;
using ui::NowPlayingState;

namespace {

SourceInfo source(uint32_t sampleRate, uint32_t bitsPerSample) {
    SourceInfo info;
    info.sampleRate = sampleRate;
    info.channels = 2;
    info.bitsPerSample = bitsPerSample;
    return info;
}

const std::vector<QueueEntry> kEntries{
    {.id = 1, .source = TrackSource("one.flac"), .title = "One"},
    {.id = 2, .source = TrackSource("two.flac"), .title = "Two"},
    {.id = 3, .source = TrackSource("three.flac"), .title = "Three"},
};

QueueSnapshot queueOf(const QueuePolicy& policy) {
    QueueSnapshot queue;
    queue.entries = kEntries;
    if (const auto upcoming = policy.upcoming()) queue.upcomingEntryId = upcoming->entryId;
    queue.shuffle = policy.shuffle();
    queue.repeat = policy.repeat();
    return queue;
}

std::string upNextTitle(const QueuePolicy& policy) {
    const auto next = ui::upNext(queueOf(policy));
    return next ? next->title : "nothing";
}

QueuePolicy playing(uint64_t entry, RepeatMode repeat = RepeatMode::Off) {
    QueuePolicy policy(1);
    policy.replace({1, 2, 3});
    policy.setRepeat(repeat);
    policy.select(entry);
    return policy;
}

} // namespace

TEST(NowPlayingTest, APcmTrackShowsItsFormatBitDepthAndSampleRate) {
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Flac, source(96000, 24), std::nullopt), L"FLAC · 24-bit / 96 kHz");
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Alac, source(44100, 16), std::nullopt), L"ALAC · 16-bit / 44.1 kHz");
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Wav, source(352800, 24), std::nullopt), L"WAV · 24-bit / 352.8 kHz");
}

TEST(NowPlayingTest, ADsdTrackShowsItsRateAsTheDecoderCountsByteFrames) {
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Dsd, source(352800, 1), std::nullopt), L"DSD64");
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Dsd, source(1411200, 1), std::nullopt), L"DSD256");
}

TEST(NowPlayingTest, ALossyTrackShowsItsBitrateAndNoBitDepth) {
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Mp3, source(44100, 24), 320u), L"MP3 · 320 kbps · 44.1 kHz");
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Aac, source(48000, 24), 256u), L"AAC · 256 kbps · 48 kHz");
    EXPECT_EQ(ui::nowPlayingFormat(AudioFormat::Mp3, source(44100, 24), std::nullopt), L"MP3 · 44.1 kHz")
        << "before the bitrate is read";
}

TEST(NowPlayingTest, AnAlbumBadgeReadsAsBefore) {
    EXPECT_EQ(ui::formatText(AudioFormat::Flac, 96000, 24), L"FLAC · 24-bit / 96 kHz");
    EXPECT_EQ(ui::formatText(AudioFormat::Dsd, 2822400, 1), L"DSD64") << "the library keeps DSD at its 1-bit rate";
    EXPECT_EQ(ui::formatText(AudioFormat::Mp3, 44100, 16), L"MP3 · 44.1 kHz");
    EXPECT_EQ(ui::formatText(std::nullopt, 96000, 24), L"24-bit / 96 kHz") << "a track of no known format";
    EXPECT_EQ(ui::formatText(AudioFormat::Flac, 0, 0), L"FLAC");
}

TEST(NowPlayingTest, EscapeLeavesFullScreenFirstThenTheView) {
    EXPECT_EQ(ui::afterEscape(NowPlayingState::FullScreen), NowPlayingState::Open);
    EXPECT_EQ(ui::afterEscape(NowPlayingState::Open), NowPlayingState::Closed);
    EXPECT_EQ(ui::afterEscape(NowPlayingState::Closed), std::nullopt) << "Escape is left to the rest of the window";
}

TEST(NowPlayingTest, LyricsShareTheViewWhereTheyFitAndFillItWhereTheyDoNot) {
    EXPECT_EQ(ui::nowPlayingLayout(true, true, 1200), NowPlayingLayout::Split);
    EXPECT_EQ(ui::nowPlayingLayout(true, true, ui::kNowPlayingSplitWidth), NowPlayingLayout::Split);
    EXPECT_EQ(ui::nowPlayingLayout(true, true, ui::kNowPlayingSplitWidth - 1), NowPlayingLayout::LyricsOnly);
    EXPECT_EQ(ui::nowPlayingLayout(false, true, 1200), NowPlayingLayout::Details) << "lyrics hidden";
    EXPECT_EQ(ui::nowPlayingLayout(true, false, 1200), NowPlayingLayout::Details) << "a track without lyrics";
    EXPECT_EQ(ui::nowPlayingLayout(true, false, 400), NowPlayingLayout::Details);
}

TEST(NowPlayingTest, TheArtistsPictureIsTheBackdropOnlyBehindTheDetailsAlone) {
    EXPECT_EQ(ui::nowPlayingBackdrop(NowPlayingLayout::Details, true), NowPlayingBackdrop::ArtistPicture);
    EXPECT_EQ(ui::nowPlayingBackdrop(NowPlayingLayout::Details, false), NowPlayingBackdrop::Cover);
    EXPECT_EQ(ui::nowPlayingBackdrop(NowPlayingLayout::Split, true), NowPlayingBackdrop::Cover);
    EXPECT_EQ(ui::nowPlayingBackdrop(NowPlayingLayout::LyricsOnly, true), NowPlayingBackdrop::Cover);
}

TEST(NowPlayingTest, UpNextIsTheEntryTheQueuePlaysAfterThisOne) {
    EXPECT_EQ(upNextTitle(playing(1)), "Two");
}

TEST(NowPlayingTest, NothingIsUpNextAtTheQueuesEnd) {
    EXPECT_EQ(upNextTitle(playing(3)), "nothing");
}

TEST(NowPlayingTest, RepeatOnePlaysTheSameTrackNext) {
    EXPECT_EQ(upNextTitle(playing(2, RepeatMode::One)), "Two");
}

TEST(NowPlayingTest, RepeatAllWrapsToTheQueuesStart) {
    EXPECT_EQ(upNextTitle(playing(3, RepeatMode::All)), "One");
}

TEST(NowPlayingTest, ShuffledUpNextIsTheTrackThatThenPlays) {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        QueuePolicy policy(seed);
        policy.replace({1, 2, 3});
        policy.setShuffle(true);
        policy.setRepeat(RepeatMode::All);
        policy.select(policy.next(false).value().entryId);
        for (int step = 0; step < 6; ++step) {
            const auto shown = ui::upNext(queueOf(policy));
            ASSERT_TRUE(shown) << "seed " << seed;
            EXPECT_EQ(shown.value().id, policy.next(true).value().entryId) << "seed " << seed << " step " << step;
        }
    }
}

TEST(NowPlayingTest, AnUpcomingEntryNoLongerListedShowsNothing) {
    QueueSnapshot queue;
    queue.entries = kEntries;
    queue.upcomingEntryId = 9;
    EXPECT_FALSE(ui::upNext(queue));
}

TEST(NowPlayingTest, TheViewRemembersWhetherItShowsTheLyrics) {
    camel::Settings s;
    EXPECT_TRUE(s.nowPlayingLyrics) << "shown at first, as the 0.6.2 lyrics view opened";
    s.nowPlayingLyrics = false;
    EXPECT_FALSE(camel::fromJson(camel::toJson(s)).nowPlayingLyrics);
    EXPECT_FALSE(camel::server::nativeSettings(camel::server::settingsDto(s)).nowPlayingLyrics) << "a Control point keeps it";
    EXPECT_FALSE(camel::resetPlayback(s).nowPlayingLyrics);
    EXPECT_TRUE(camel::resetInterface(s).nowPlayingLyrics);
    camel::Settings server;
    camel::copyComputerSettings(s, server);
    EXPECT_FALSE(server.nowPlayingLyrics);
    EXPECT_TRUE(camel::fromJson("{}").nowPlayingLyrics);
}
