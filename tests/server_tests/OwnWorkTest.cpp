// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include "ControlPoint/OwnWork.h"

using camel::audio::ErrorCode;
using camel::server::CommandKind;
using camel::server::Failure;
using camel::server::FinishedWork;

TEST(OwnWork, OnlyTheWindowThatAskedTellsOfAFailure) {
    ui::OwnWork asked, other;
    asked.submitted(7, CommandKind::AddLibraryRoot, "D:/Gone");
    other.submitted(6, CommandKind::SetFavorite, {});
    const FinishedWork refused{7, Failure{ErrorCode::FileOpen, "cannot access library path: D:/Gone"}};
    const auto told = asked.failed(refused);
    ASSERT_TRUE(told);
    EXPECT_EQ(told->folder, "D:/Gone");
    EXPECT_EQ(told->failure.code, ErrorCode::FileOpen);
    EXPECT_FALSE(other.failed(refused));
    EXPECT_FALSE(asked.failed(refused));
}

TEST(OwnWork, ACommandsEndIsOnlyForTheWindowThatAsked) {
    ui::OwnWork asked, other;
    asked.submitted(7, CommandKind::Play, {});
    other.submitted(8, CommandKind::Play, {});
    EXPECT_TRUE(asked.asked(7));
    EXPECT_FALSE(other.asked(7));
    EXPECT_TRUE(other.asked(8));
    EXPECT_FALSE(asked.asked(8));
}

TEST(OwnWork, WorkThatSucceededTellsNothing) {
    ui::OwnWork own;
    own.submitted(3, CommandKind::AddLibraryRoot, "D:/Music");
    EXPECT_FALSE(own.failed({3, std::nullopt}));
}
