// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The sleep timer (OP-R151) with a fake clock: each choice fades over its last seconds and then pauses.
#include <gtest/gtest.h>

#include "Server/Playback/SleepTimer.h"

using namespace camel::server;

namespace {

SleepPlayback playing(uint64_t entry, double position, double total, bool last = false) {
    return {true, entry, last, position, total};
}

} // namespace

TEST(SleepTimer, AtATimeItFadesOverItsLastSecondsThenPauses) {
    constexpr int64_t kStart = 1'000'000, kMinute = 60'000;
    SleepTimerState state{SleepKind::AtTime, kStart + 15 * kMinute};
    const auto at = [&](int64_t ms) { return sleepStep(state, playing(1, 0, 0), kStart + ms); };
    EXPECT_EQ(at(0).gain, 1.0);
    EXPECT_FALSE(at(0).pause);
    EXPECT_EQ(at(15 * kMinute - 10'000).gain, 1.0) << "before the fade";
    EXPECT_DOUBLE_EQ(at(15 * kMinute - 4'000).gain, 0.5) << "half way through the eight-second fade";
    EXPECT_FALSE(at(15 * kMinute - 4'000).pause);
    const auto end = at(15 * kMinute);
    EXPECT_EQ(end.gain, 0.0);
    EXPECT_TRUE(end.pause);
    EXPECT_TRUE(at(15 * kMinute + 3'000).pause) << "a look that came late still pauses";
}

TEST(SleepTimer, AfterTheTrackItPausesBeforeTheNextOneIsHeard) {
    SleepTimerState state{SleepKind::AfterTrack, 0, 7};
    EXPECT_EQ(sleepStep(state, playing(7, 100, 300), 0).gain, 1.0);
    EXPECT_FALSE(sleepStep(state, playing(7, 100, 300), 0).pause);
    EXPECT_DOUBLE_EQ(sleepStep(state, playing(7, 300 - 4 - kSleepTrackEndSeconds, 300), 0).gain, 0.5);
    EXPECT_TRUE(sleepStep(state, playing(7, 300 - kSleepTrackEndSeconds, 300), 0).pause);
    EXPECT_TRUE(sleepStep(state, playing(8, 0.1, 200), 0).pause) << "the next track started before a look";
}

TEST(SleepTimer, AfterTheAlbumItWaitsForTheAlbumsLastTrack) {
    SleepTimerState state{SleepKind::AfterAlbum};
    EXPECT_FALSE(sleepStep(state, playing(1, 299, 300), 0).pause) << "the album goes on";
    EXPECT_FALSE(sleepStep(state, playing(2, 10, 200), 0).pause);
    EXPECT_FALSE(sleepStep(state, playing(3, 10, 200, true), 0).pause);
    EXPECT_EQ(state.entry, 3U) << "the album's last track is known";
    EXPECT_DOUBLE_EQ(sleepStep(state, playing(3, 200 - 2 - kSleepTrackEndSeconds, 200, true), 0).gain, 0.25);
    EXPECT_TRUE(sleepStep(state, playing(4, 0, 180), 0).pause) << "another album started";
}

TEST(SleepTimer, ATrackOfUnknownLengthWaitsForTheNextOne) {
    SleepTimerState state{SleepKind::AfterTrack, 0, 5};
    EXPECT_FALSE(sleepStep(state, playing(5, 1000, 0), 0).pause);
    EXPECT_EQ(sleepStep(state, playing(5, 1000, 0), 0).gain, 1.0);
    EXPECT_TRUE(sleepStep(state, playing(6, 0, 0), 0).pause);
}
