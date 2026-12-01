// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The order button says in words which way its list runs.
#include <gtest/gtest.h>

#include <string>

#include "ControlPoint/SortOrder.h"

using camel::server::AlbumSort;
using camel::server::TrackSort;

TEST(SortOrderTest, TheWordsFollowTheWayEachListRuns) {
    const auto words = [](auto sort, bool descending) { return std::wstring(ui::orderWords(sort, descending)); };
    EXPECT_EQ(words(AlbumSort::Title, false), L"Library_OrderAZ");
    EXPECT_EQ(words(AlbumSort::Artist, true), L"Library_OrderZA");
    EXPECT_EQ(words(AlbumSort::Year, false), L"Library_OrderNewest") << "the album wall shows the latest year first";
    EXPECT_EQ(words(AlbumSort::Year, true), L"Library_OrderOldest");
    EXPECT_EQ(words(AlbumSort::Added, false), L"Library_OrderNewest");
    EXPECT_EQ(words(AlbumSort::Added, true), L"Library_OrderOldest");
    EXPECT_EQ(words(TrackSort::Album, false), L"Library_OrderAZ");
    EXPECT_EQ(words(TrackSort::Title, true), L"Library_OrderZA");
    EXPECT_EQ(words(TrackSort::Year, false), L"Library_OrderOldest") << "the track list shows the earliest year first";
    EXPECT_EQ(words(TrackSort::Added, true), L"Library_OrderNewest");
    EXPECT_EQ(words(TrackSort::Duration, false), L"Library_OrderShortest");
    EXPECT_EQ(words(TrackSort::Duration, true), L"Library_OrderLongest");
}
