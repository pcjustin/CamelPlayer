// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#include <objbase.h>
#else
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <pthread.h>
#include <unistd.h>
#endif

#include <chrono>
#include <thread>

#include "Common/platform/Threads.h"

namespace platform = camel::platform;
using Ends = platform::BackgroundMode::Ends;

namespace {

template <class Work> void onAThreadOfItsOwn(Work work) {
    std::thread(work).join();
}

#if defined(_WIN32)
bool inBackgroundMode() {
    const bool began = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
    if (began) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    return !began;
}

bool componentsReady() {
    APTTYPE type{};
    APTTYPEQUALIFIER qualifier{};
    return SUCCEEDED(CoGetApartmentType(&type, &qualifier)) && qualifier != APTTYPEQUALIFIER_IMPLICIT_MTA;
}
#else
bool inBackgroundMode() {
    return qos_class_self() == QOS_CLASS_BACKGROUND;
}

bool keptAwake() {
    CFDictionaryRef byProcess = nullptr;
    if (IOPMCopyAssertionsByProcess(&byProcess) != kIOReturnSuccess || !byProcess) return false;
    const int pid = getpid();
    const CFNumberRef key = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
    bool kept = false;
    if (const auto assertions = static_cast<CFArrayRef>(CFDictionaryGetValue(byProcess, key)))
        for (CFIndex i = 0; i < CFArrayGetCount(assertions); i++) {
            const auto assertion = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(assertions, i));
            const auto type = CFDictionaryGetValue(assertion, kIOPMAssertionTypeKey);
            kept = kept || (type && CFEqual(type, kIOPMAssertionTypePreventUserIdleSystemSleep));
        }
    CFRelease(key);
    CFRelease(byProcess);
    return kept;
}
#endif

} // namespace

TEST(PlatformThreadPriority, AThreadTellsItsOwn) {
    onAThreadOfItsOwn([] {
        platform::raiseThreadPriority(platform::RaisedPriority::Highest);
        const auto priority = platform::threadPriority();
        EXPECT_TRUE(priority.known);
        EXPECT_GT(priority.now, 0);
#if defined(_WIN32)
        EXPECT_EQ(priority.base, THREAD_PRIORITY_HIGHEST);
        EXPECT_EQ(priority.relative, THREAD_PRIORITY_HIGHEST);
#endif
    });
}

TEST(PlatformThreadPriority, AThreadIsRaisedAboveTheOthers) {
    onAThreadOfItsOwn([] {
        platform::raiseThreadPriority(platform::RaisedPriority::AboveNormal);
#if defined(_WIN32)
        EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_ABOVE_NORMAL);
#else
        EXPECT_EQ(qos_class_self(), QOS_CLASS_USER_INITIATED);
#endif
        platform::raiseThreadPriority(platform::RaisedPriority::Highest);
#if defined(_WIN32)
        EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_HIGHEST);
#else
        EXPECT_EQ(qos_class_self(), QOS_CLASS_USER_INTERACTIVE);
#endif
    });
}

TEST(PlatformBackgroundMode, TheModeLastsAsLongAsItsScope) {
    for (const auto ends : {Ends::IfItBegan, Ends::Always})
        onAThreadOfItsOwn([ends] {
            EXPECT_FALSE(inBackgroundMode());
            {
                const platform::BackgroundMode background(ends);
                EXPECT_TRUE(inBackgroundMode());
            }
            EXPECT_FALSE(inBackgroundMode());
        });
}

TEST(PlatformBackgroundMode, AnInnerScopeThatDidNotBeginItLeavesTheOuterOneOn) {
    onAThreadOfItsOwn([] {
        const platform::BackgroundMode outer(Ends::IfItBegan);
        {
            const platform::BackgroundMode inner(Ends::IfItBegan);
        }
        EXPECT_TRUE(inBackgroundMode());
    });
}

TEST(PlatformBackgroundMode, AnInnerScopeThatAlwaysEndsItEndsTheOuterOneToo) {
    onAThreadOfItsOwn([] {
        const platform::BackgroundMode outer(Ends::IfItBegan);
        {
            const platform::BackgroundMode inner(Ends::Always);
        }
        EXPECT_FALSE(inBackgroundMode());
    });
}

#if defined(_WIN32)
TEST(PlatformSystemComponents, TheyAreReadyInTheirScopeAlone) {
    onAThreadOfItsOwn([] {
        EXPECT_FALSE(componentsReady());
        {
            const platform::SystemComponents outer;
            {
                const platform::SystemComponents inner;
            }
            EXPECT_TRUE(componentsReady());
        }
        EXPECT_FALSE(componentsReady());
    });
}

TEST(PlatformSystemComponents, AThreadSetUpOtherwiseKeepsItsSetting) {
    onAThreadOfItsOwn([] {
        ASSERT_EQ(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), S_OK);
        {
            const platform::SystemComponents refused;
        }
        APTTYPE type{};
        APTTYPEQUALIFIER qualifier{};
        EXPECT_EQ(CoGetApartmentType(&type, &qualifier), S_OK);
        CoUninitialize();
    });
}
#endif

TEST(PlatformThreadTime, WorkCountsAndSleepDoesNot) {
    onAThreadOfItsOwn([] {
        using Clock = std::chrono::steady_clock;
        const double start = platform::threadCpuMilliseconds();
        platform::sleepForOneTimerWait(std::chrono::milliseconds(100));
        const double slept = platform::threadCpuMilliseconds();
        EXPECT_LT(slept - start, 50.0);
        const auto limit = Clock::now() + std::chrono::seconds(20);
        while (platform::threadCpuMilliseconds() - slept < 50.0 && Clock::now() < limit) {
        }
        EXPECT_GE(platform::threadCpuMilliseconds() - slept, 50.0);
    });
}

TEST(PlatformThreadTime, StepsAreFarShorterThanOneRead) {
    onAThreadOfItsOwn([] {
        using Clock = std::chrono::steady_clock;
        const double start = platform::threadCpuMilliseconds();
        const auto limit = Clock::now() + std::chrono::seconds(20);
        double now = start;
        while (now == start && Clock::now() < limit) now = platform::threadCpuMilliseconds();
        EXPECT_GT(now, start);
        EXPECT_LT(now - start, 0.05);
    });
}

TEST(PlatformSleep, AWaitLastsAboutTheTimeAsked) {
    constexpr double kTimerTickMs = 16.0;
    const auto start = std::chrono::steady_clock::now();
    platform::sleepForOneTimerWait(std::chrono::milliseconds(60));
    const double slept = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    EXPECT_GE(slept, 60.0 - kTimerTickMs);
}

TEST(PlatformPower, TheSystemIsKeptAwakeUntilLetGo) {
    onAThreadOfItsOwn([] {
#if defined(_WIN32)
        const auto kept = [] { return (SetThreadExecutionState(ES_CONTINUOUS) & ES_SYSTEM_REQUIRED) != 0; };
#else
        const auto kept = keptAwake;
#endif
        platform::keepSystemAwakeFromThisThread(true);
        EXPECT_TRUE(kept());
        platform::keepSystemAwakeFromThisThread(true);
        platform::keepSystemAwakeFromThisThread(false);
        EXPECT_FALSE(kept());
    });
}
