// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>

#include "OutputBridge/IOutput.h"

namespace camel::audio {

class LostTime {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr double kLeastMs = 5;
    static constexpr auto kWindow = std::chrono::milliseconds(500);
    static constexpr int kMostWindowsOfOneLoss = 5;

    void reset(uint32_t sampleRate, double periodMs) noexcept {
        restart();
        rate_ = sampleRate;
        periodMs_.store(periodMs, std::memory_order_relaxed);
        losses_.store(0, std::memory_order_relaxed);
        longestMs_.store(0, std::memory_order_relaxed);
    }

    void restart() noexcept {
        if (windowsFallen_ > 1) count(*usual_ - lastLeadMs_);
        began_.reset();
        usual_.reset();
        settled_ = false;
        windowsFallen_ = 0;
    }

    void took(uint64_t frames, Clock::time_point now) noexcept {
        if (!began_) {
            began_ = now;
            frames_ = 0;
            openWindow(now);
        } else if (now - windowBegan_ >= kWindow) {
            closeWindow();
            openWindow(now);
        }
        frames_ += frames;
        const std::chrono::duration<double, std::milli> passed = now - *began_;
        highestLeadMs_ = std::max(highestLeadMs_, double(frames_) * 1000.0 / rate_ - passed.count());
    }

    void report(OutputStatus& status) const {
        status.lateCallbacks = losses_.load(std::memory_order_relaxed);
        status.longestGapMs = longestMs_.load(std::memory_order_relaxed);
        status.periodMs = periodMs_.load(std::memory_order_relaxed);
        char text[80];
        const int length = snprintf(text, sizeof text, ", late callbacks %llu (longest gap %.1f ms)",
                                    static_cast<unsigned long long>(status.lateCallbacks), status.longestGapMs);
        if (length > 0 && size_t(length) < sizeof text) status.detail += text;
    }

private:
    void openWindow(Clock::time_point now) noexcept {
        windowBegan_ = now;
        highestLeadMs_ = std::numeric_limits<double>::lowest();
    }

    void count(double lostMs) noexcept {
        if (lostMs > longestMs_.load(std::memory_order_relaxed)) longestMs_.store(lostMs, std::memory_order_relaxed);
        losses_.fetch_add(1, std::memory_order_relaxed);
    }

    void closeWindow() noexcept {
        if (!settled_) {
            settled_ = true;
            return;
        }
        const double lostMs = usual_.value_or(highestLeadMs_) - highestLeadMs_;
        if (lostMs > kLeastMs) {
            const bool stillFalls = !windowsFallen_ || lastLeadMs_ - highestLeadMs_ > kLeastMs;
            lastLeadMs_ = highestLeadMs_;
            if (++windowsFallen_ < kMostWindowsOfOneLoss && stillFalls) return;
            count(lostMs);
        }
        windowsFallen_ = 0;
        usual_ = highestLeadMs_;
    }

    std::atomic<uint64_t> losses_{0};
    std::atomic<double> longestMs_{0}, periodMs_{0};
    uint32_t rate_ = 0;
    uint64_t frames_ = 0;
    std::optional<Clock::time_point> began_;
    Clock::time_point windowBegan_;
    double highestLeadMs_ = 0, lastLeadMs_ = 0;
    std::optional<double> usual_;
    bool settled_ = false;
    int windowsFallen_ = 0;
};

} // namespace camel::audio
