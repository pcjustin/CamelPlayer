// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>

#include "OutputBridge/RateCheck.h"

using camel::audio::RateCheck;
using namespace std::chrono_literals;

namespace {

constexpr uint32_t kBuffer = 1024;

struct Found {
    uint32_t rate = 0;
    double afterSeconds = 0;
};

std::chrono::nanoseconds lasting(double frames, double rate) {
    return std::chrono::nanoseconds(int64_t(1e9 * frames / rate));
}

std::optional<Found> found(uint32_t opened, double runsAt, int burst = 1, std::chrono::nanoseconds rendering = 0ns,
                           double seconds = 30) {
    RateCheck check;
    check.restart(opened);
    const auto began = RateCheck::Clock::time_point{} + 1h;
    for (uint64_t call = 0; double(call) * kBuffer < seconds * runsAt; ++call) {
        const uint64_t firstOfBurst = call - call % uint64_t(burst);
        const auto asked = began + lasting(double(firstOfBurst) * kBuffer, runsAt);
        if (const auto rate = check.took(kBuffer, asked, asked + rendering))
            return Found{*rate, std::chrono::duration<double>(asked - began).count()};
    }
    return std::nullopt;
}

} // namespace

TEST(RateCheck, TheRateADeviceRunsAtIsFoundWithinItsFirstSeconds) {
    for (const uint32_t opened : {44100U, 48000U, 192000U, 352800U, 384000U, 705600U, 768000U, 1411200U}) {
        for (const uint32_t runsAt : {44100U, 48000U, 96000U, 705600U, 768000U}) {
            const auto rate = found(opened, runsAt);
            ASSERT_TRUE(rate) << opened << " running at " << runsAt;
            EXPECT_EQ(rate->rate, runsAt) << opened;
            EXPECT_LT(rate->afterSeconds, 1.3) << opened << " running at " << runsAt;
        }
    }
}

TEST(RateCheck, AClockALittleOffOrBurstsOfBuffersAreNotTakenForAnotherRate) {
    for (const double off : {0.9995, 1.0, 1.0005}) {
        const auto rate = found(768000, 768000 * off);
        ASSERT_TRUE(rate) << off;
        EXPECT_EQ(rate->rate, 768000U) << off;
    }
    for (const int burst : {2, 5, 16, 24}) {
        const auto rate = found(768000, 768000, burst);
        EXPECT_TRUE(!rate || rate->rate == 768000) << "bursts of " << burst;
    }
}

TEST(RateCheck, ARateBetweenTheStandardOnesSaysNothing) {
    EXPECT_FALSE(found(768000, 735000));
    EXPECT_FALSE(found(768000, 768000 * 0.6));
}

TEST(RateCheck, ADeviceSlowedByItsRenderingSaysNothing) {
    EXPECT_FALSE(found(768000, 384000, 1, lasting(kBuffer * 1.5, 768000)));
    EXPECT_TRUE(found(768000, 384000, 1, lasting(kBuffer * 0.5, 768000)));
}

TEST(RateCheck, AnAnswerComesOnceAStart) {
    RateCheck check;
    const auto began = RateCheck::Clock::time_point{} + 1h;
    for (int start = 0; start < 2; ++start) {
        check.restart(768000);
        int answers = 0;
        for (uint64_t call = 0; call < 5000; ++call) {
            const auto asked = began + lasting(double(call) * kBuffer, 705600);
            if (check.took(kBuffer, asked, asked)) ++answers;
        }
        EXPECT_EQ(answers, 1) << start;
    }
}
