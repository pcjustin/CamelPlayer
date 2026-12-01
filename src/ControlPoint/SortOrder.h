// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "Server/Library/LibraryViews.h"

namespace ui {

// The resource key saying which way a list in this order runs. The album wall shows the latest year and the latest
// added first, the track list the earliest.
inline const wchar_t* orderWords(camel::server::AlbumSort sort, bool descending) {
    using camel::server::AlbumSort;
    if (sort == AlbumSort::Year || sort == AlbumSort::Added) return descending ? L"Library_OrderOldest" : L"Library_OrderNewest";
    return descending ? L"Library_OrderZA" : L"Library_OrderAZ";
}

inline const wchar_t* orderWords(camel::server::TrackSort sort, bool descending) {
    using camel::server::TrackSort;
    if (sort == TrackSort::Year || sort == TrackSort::Added) return descending ? L"Library_OrderNewest" : L"Library_OrderOldest";
    if (sort == TrackSort::Duration) return descending ? L"Library_OrderLongest" : L"Library_OrderShortest";
    return descending ? L"Library_OrderZA" : L"Library_OrderAZ";
}

} // namespace ui
