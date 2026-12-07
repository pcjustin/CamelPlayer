// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Threads.h"

#include <windows.h>
#include <objbase.h>

#pragma comment(lib, "ole32.lib")

namespace camel::platform {

uint32_t threadId() {
    return GetCurrentThreadId();
}

double threadCpuMilliseconds() {
    FILETIME created{}, exited{}, kernel{}, user{};
    GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
    const auto milliseconds = [](FILETIME t) { return (double(t.dwHighDateTime) * 4294967296.0 + t.dwLowDateTime) / 10000.0; };
    return milliseconds(kernel) + milliseconds(user);
}

void raiseThreadPriority(RaisedPriority priority) {
    SetThreadPriority(GetCurrentThread(),
                      priority == RaisedPriority::Highest ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL);
}

BackgroundMode::BackgroundMode(Ends ends)
    : ends_(SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != FALSE || ends == Ends::Always) {}

BackgroundMode::~BackgroundMode() {
    if (ends_) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
}

SystemComponents::SystemComponents() : ready_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}

SystemComponents::~SystemComponents() {
    if (ready_) CoUninitialize();
}

void sleepForOneTimerWait(std::chrono::milliseconds time) {
    Sleep(DWORD(time.count()));
}

void keepSystemAwakeFromThisThread(bool awake) {
    SetThreadExecutionState(awake ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
}

} // namespace camel::platform
