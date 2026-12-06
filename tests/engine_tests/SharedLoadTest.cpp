// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What several engines at once ask of a network share (docs/Plan.md §5.12).
#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include "Engine/SharedLoad.h"

using namespace camel::audio;

// The rate an engine measured stays while it starts reading, whatever another engine reading elsewhere does meanwhile.
TEST(SharedLoad, AMeasuredRateOutlastsAnotherReadersTickBeforeItsOwnReadsBegin) {
    const int first = 0, other = 0;
    const std::filesystem::path share = L"\\\\nas\\measured", elsewhere = L"\\\\nas\\elsewhere";
    load::setShareRate(share, 5e6);
    load::setShareRead(&other, elsewhere, 1e6);
    ASSERT_TRUE(load::shareRate(share));
    EXPECT_DOUBLE_EQ(*load::shareRate(share), 5e6);
    load::setShareRead(&first, share, 2e6);
    load::setShareRead(&first, {}, 0.0);
    load::setShareRead(&other, {}, 0.0);
    EXPECT_FALSE(load::shareRate(share)) << "forgotten once nothing reads it";
}

// A group whose clock has not registered yet, as just after the clock passed to another member, gives way through a member
// that has; one that none can ask counts as alone rather than as giving way (CR3-R06-06).
TEST(SharedLoad, AGroupWhoseClockIsNotRegisteredGivesWayThroughAnotherMember) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2100)); // past another test's give-way
    const int alone = 0, member = 0, group = 0, mute = 0;
    bool asked = false;
    load::setPlaying(&alone, false, [] {});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    load::setPlaying(&member, true, [&] { asked = true; }, &group, false);
    EXPECT_EQ(load::ranShort(&alone), load::Shortfall::GivingWay);
    EXPECT_TRUE(asked) << "the group's member was asked";
    load::setNotPlaying(&member);
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    load::setPlaying(&mute, true, {});
    EXPECT_EQ(load::ranShort(&alone), load::Shortfall::Alone) << "nothing can give way";
    load::setNotPlaying(&mute);
    load::setNotPlaying(&alone);
}
