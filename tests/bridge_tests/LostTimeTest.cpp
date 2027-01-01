// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "OutputBridge/LostTime.h"

using camel::audio::LostTime;
using camel::audio::OutputStatus;
using namespace std::chrono_literals;

namespace {

constexpr uint32_t kRate = 44100;
constexpr uint64_t kPeriod = 441;

class Device {
public:
    explicit Device(int burst = 1, double speed = 1.0) : burst_(burst), wait_(int64_t(1e7 * burst / speed)) {
        lost.reset(kRate, 10);
    }

    void plays(std::chrono::milliseconds time) {
        for (const auto until = now_ + time; now_ < until; now_ += wait_)
            for (int i = 0; i < burst_; ++i) lost.took(kPeriod, now_ + i * 100us);
    }
    void holds(std::chrono::milliseconds time) { now_ += time; }
    OutputStatus status() const {
        OutputStatus status;
        lost.report(status);
        return status;
    }

    LostTime lost;

private:
    int burst_;
    std::chrono::nanoseconds wait_;
    LostTime::Clock::time_point now_ = LostTime::Clock::time_point{} + 1h;
};

} // namespace

TEST(LostTime, ADeviceThatTakesAudioInStepOrInBurstsLosesNone) {
    for (const int burst : {1, 4, 8}) {
        Device device(burst);
        device.plays(60s);
        EXPECT_EQ(device.status().lateCallbacks, 0U) << burst << " buffers at once";
    }
}

TEST(LostTime, AClockAThousandthOffLosesNoneInHours) {
    for (const double speed : {0.999, 1.001}) {
        Device device(1, speed);
        device.plays(2h);
        EXPECT_EQ(device.status().lateCallbacks, 0U) << speed;
    }
}

TEST(LostTime, AHoldIsOneLossWhereverItFalls) {
    for (const int burst : {1, 4})
        for (auto before = 2000ms; before < 2600ms; before += 30ms) {
            SCOPED_TRACE(testing::Message() << burst << " at once, held after " << before.count() << " ms");
            Device device(burst);
            device.plays(before);
            device.holds(150ms);
            device.plays(2s);
            EXPECT_EQ(device.status().lateCallbacks, 1U);
            EXPECT_NEAR(device.status().longestGapMs, 150.0, 1.0);
        }
}

TEST(LostTime, ARefillThatComesLateButCatchesUpLosesNone) {
    Device device;
    device.plays(2s);
    device.holds(150ms);
    device.lost.took(15 * kPeriod, LostTime::Clock::time_point{} + 1h + 2150ms);
    device.plays(2s);
    EXPECT_EQ(device.status().lateCallbacks, 0U);
}

TEST(LostTime, EveryLossCountsAndTheLongestIsKept) {
    Device device;
    for (const auto held : {20ms, 80ms, 40ms}) {
        device.plays(3s);
        device.holds(held);
    }
    device.plays(3s);
    EXPECT_EQ(device.status().lateCallbacks, 3U);
    EXPECT_NEAR(device.status().longestGapMs, 80.0, 1.0);
    EXPECT_EQ(device.status().periodMs, 10.0);
    EXPECT_EQ(device.status().detail, ", late callbacks 3 (longest gap 80.0 ms)");
}

TEST(LostTime, APauseLosesNoneAndKeepsTheCount) {
    Device device;
    device.plays(3s);
    device.holds(50ms);
    device.plays(2s);
    device.holds(10s);
    device.lost.restart();
    device.plays(3s);
    EXPECT_EQ(device.status().lateCallbacks, 1U);
    device.lost.reset(kRate, 10);
    EXPECT_EQ(device.status().lateCallbacks, 0U);
}
