// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// What several engines at once ask of a network share (docs/Plan.md §5.12).
#include <gtest/gtest.h>

#include "Engine/SharedLoad.h"

using namespace camel::audio;

// The rate an engine measured stays while it starts reading, whatever another engine reading elsewhere does meanwhile.
TEST(SharedLoad, AMeasuredRateOutlastsAnotherReadersTickBeforeItsOwnReadsBegin) {
    const int first = 0, other = 0;
    const std::wstring share = L"\\\\nas\\measured", elsewhere = L"\\\\nas\\elsewhere";
    load::setShareRate(share, 5e6);
    load::setShareRead(&other, elsewhere, 1e6);
    ASSERT_TRUE(load::shareRate(share));
    EXPECT_DOUBLE_EQ(*load::shareRate(share), 5e6);
    load::setShareRead(&first, share, 2e6);
    load::setShareRead(&first, {}, 0.0);
    load::setShareRead(&other, {}, 0.0);
    EXPECT_FALSE(load::shareRate(share)) << "forgotten once nothing reads it";
}
