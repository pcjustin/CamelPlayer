// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LocalTime.h"

#include <windows.h>

namespace camel::platform {

LocalTime localTime() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return {t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds};
}

int32_t utcOffsetMinutes() {
    FILETIME utc{}, local{};
    GetSystemTimeAsFileTime(&utc);
    if (!FileTimeToLocalFileTime(&utc, &local)) return 0;
    const auto ticks = [](FILETIME t) { return int64_t((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime); };
    return int32_t((ticks(local) - ticks(utc)) / (10'000'000LL * 60));
}

} // namespace camel::platform
