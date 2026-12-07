// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <windows.h>
#include <objbase.h>

#include <chrono>
#include <thread>

#include "Common/platform/Threads.h"

namespace platform = camel::platform;
using Ends = platform::BackgroundMode::Ends;

namespace {

template <class Work> void onAThreadOfItsOwn(Work work) {
    std::thread(work).join();
}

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

} // namespace

TEST(PlatformThreadPriority, AThreadIsRaisedAboveTheOthers) {
    onAThreadOfItsOwn([] {
        platform::raiseThreadPriority(platform::RaisedPriority::AboveNormal);
        EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_ABOVE_NORMAL);
        platform::raiseThreadPriority(platform::RaisedPriority::Highest);
        EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_HIGHEST);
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

TEST(PlatformSleep, AWaitLastsAboutTheTimeAsked) {
    constexpr double kTimerTickMs = 16.0;
    const auto start = std::chrono::steady_clock::now();
    platform::sleepForOneTimerWait(std::chrono::milliseconds(60));
    const double slept = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    EXPECT_GE(slept, 60.0 - kTimerTickMs);
}

TEST(PlatformPower, TheSystemIsKeptAwakeUntilLetGo) {
    onAThreadOfItsOwn([] {
        const auto kept = [] { return (SetThreadExecutionState(ES_CONTINUOUS) & ES_SYSTEM_REQUIRED) != 0; };
        platform::keepSystemAwakeFromThisThread(true);
        EXPECT_TRUE(kept());
        platform::keepSystemAwakeFromThisThread(true);
        platform::keepSystemAwakeFromThisThread(false);
        EXPECT_FALSE(kept());
    });
}
