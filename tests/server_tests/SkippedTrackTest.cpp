// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <string>

#include "ControlPoint/SkippedTrack.h"

using namespace camel::audio;
using namespace camel::server;

namespace {

PlaybackSnapshot skippedSurround(uint64_t serial) {
    PlaybackSnapshot playback;
    TrackSkipped skipped;
    skipped.serial = serial;
    skipped.title = "One";
    skipped.code = ErrorCode::FormatNotSupported;
    skipped.detail = "no bit-perfect format";
    skipped.format = AudioFormat::Flac;
    skipped.source = SourceInfo{48000, 6, 24, 960000, {}};
    playback.skipped = skipped;
    return playback;
}

PlaybackSnapshot withItsError(PlaybackSnapshot playback) {
    playback.error = playback.skipped->code;
    playback.errorDetail = playback.skipped->detail;
    return playback;
}

} // namespace

TEST(SkippedTrack, TheRefusedFormatIsWrittenAsElsewhere) {
    auto skipped = *skippedSurround(1).skipped;
    EXPECT_EQ(ui::refusedFormat(skipped), L"FLAC · 24-bit / 48 kHz · 6 ch");
    skipped.format.reset();
    EXPECT_FALSE(ui::refusedFormat(skipped)) << "a Server of 0.6.4 does not say it";
    skipped = *skippedSurround(1).skipped;
    skipped.code = ErrorCode::DeviceLost;
    EXPECT_FALSE(ui::refusedFormat(skipped));
}

TEST(SkippedTrack, TheErrorOfTheSkipIsKnownAndAnothersIsNot) {
    auto playback = withItsError(skippedSurround(1));
    EXPECT_TRUE(ui::errorIsTheSkips(playback));
    playback.error = ErrorCode::DeviceLost;
    EXPECT_FALSE(ui::errorIsTheSkips(playback));
    EXPECT_FALSE(ui::errorIsTheSkips({}));
}

TEST(SkippedTrack, EachSkipIsToldOnce) {
    ui::SkipsTold told;
    EXPECT_FALSE(told.take("a", {}));
    EXPECT_TRUE(told.take("a", skippedSurround(1)));
    EXPECT_FALSE(told.take("a", withItsError(skippedSurround(1))));
    EXPECT_TRUE(told.take("a", skippedSurround(2)));
}

TEST(SkippedTrack, ASkipFromBeforeTheZoneWasFollowedIsToldOnlyWhileItsErrorStands) {
    ui::SkipsTold told;
    EXPECT_FALSE(told.take("a", skippedSurround(3)));
    EXPECT_TRUE(told.take("b", withItsError(skippedSurround(3))));
}
