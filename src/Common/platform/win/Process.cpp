// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Process.h"

#include <windows.h>

#include <string>

namespace camel::platform {

std::filesystem::path programPath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

uint32_t processId() {
    return GetCurrentProcessId();
}

double millisecondsSinceProcessStart() {
    FILETIME created{}, exited{}, kernel{}, user{}, current{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    GetSystemTimePreciseAsFileTime(&current);
    const auto ticks = [](const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    return double(ticks(current) - ticks(created)) / 10'000.0;
}

} // namespace camel::platform
