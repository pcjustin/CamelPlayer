// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Threads.h"

#include <windows.h>
#include <intrin.h>
#include <objbase.h>
#include <winternl.h>

#include <chrono>

#pragma comment(lib, "ntdll.lib")
#pragma comment(lib, "ole32.lib")

namespace camel::platform {

namespace {

double measuredCyclesPerMillisecond() {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const uint64_t startCycles = __rdtsc();
    std::chrono::duration<double, std::milli> passed{};
    while (passed.count() < 10.0) passed = Clock::now() - start;
    return double(__rdtsc() - startCycles) / passed.count();
}

struct ThreadBasicInformation {
    NTSTATUS exitStatus;
    void* teb;
    HANDLE process, thread;
    ULONG_PTR affinity;
    LONG priority, basePriority;
};

} // namespace

uint32_t threadId() {
    return GetCurrentThreadId();
}

double threadCpuMilliseconds() {
    static const double cyclesPerMillisecond = measuredCyclesPerMillisecond();
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return double(cycles) / cyclesPerMillisecond;
}

void raiseThreadPriority(RaisedPriority priority) {
    SetThreadPriority(GetCurrentThread(),
                      priority == RaisedPriority::Highest ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL);
}

ThreadPriority threadPriority() {
    constexpr auto kThreadBasicInformation = THREADINFOCLASS(0);
    ThreadBasicInformation info{};
    if (!NT_SUCCESS(NtQueryInformationThread(GetCurrentThread(), kThreadBasicInformation, &info, sizeof info, nullptr)))
        return {};
    return {true, info.priority, info.basePriority, GetThreadPriority(GetCurrentThread())};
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
