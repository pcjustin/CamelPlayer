// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/LocalTime.h"

#include <ctime>

namespace camel::platform {

LocalTime localTime() {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm t{};
    localtime_r(&now.tv_sec, &t);
    return {unsigned(t.tm_year + 1900),
            unsigned(t.tm_mon + 1),
            unsigned(t.tm_mday),
            unsigned(t.tm_hour),
            unsigned(t.tm_min),
            unsigned(t.tm_sec),
            unsigned(now.tv_nsec / 1'000'000)};
}

int32_t utcOffsetMinutes() {
    const time_t now = time(nullptr);
    tm t{};
    if (!localtime_r(&now, &t)) return 0;
    return int32_t(t.tm_gmtoff / 60);
}

} // namespace camel::platform
