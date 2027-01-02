// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

namespace camel::audio {

class RateCheck {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kSettlesWithin = std::chrono::milliseconds(100);
    static constexpr auto kWindow = std::chrono::milliseconds(500);
    static constexpr double kTolerance = 0.005;

    void restart(uint32_t openedRate) noexcept {
        openedRate_ = openedRate;
        windowBegan_.reset();
        settled_ = decided_ = false;
        previousRate_ = 0;
    }

    std::optional<uint32_t> took(uint64_t frames, Clock::time_point asked, Clock::time_point given) noexcept {
        if (decided_) return std::nullopt;
        if (!windowBegan_) {
            openWindow(asked);
        } else if (asked - *windowBegan_ >= (settled_ ? kWindow : kSettlesWithin)) {
            const uint32_t rate = settled_ && !heldUp_ ? standardRateNear(asked) : 0;
            decided_ = rate && rate == previousRate_;
            if (decided_) return rate;
            previousRate_ = rate;
            settled_ = true;
            openWindow(asked);
        }
        frames_ += frames;
        heldUp_ = heldUp_ || given - asked > std::chrono::duration<double>(double(frames) / openedRate_);
        return std::nullopt;
    }

private:
    void openWindow(Clock::time_point now) noexcept {
        windowBegan_ = now;
        frames_ = 0;
        heldUp_ = false;
    }

    uint32_t standardRateNear(Clock::time_point now) const noexcept {
        const double measured = double(frames_) / std::chrono::duration<double>(now - *windowBegan_).count();
        for (const uint32_t family : {44100U, 48000U})
            for (uint32_t multiple = 1; multiple <= 64; multiple *= 2)
                if (const uint32_t rate = family * multiple; std::abs(measured / rate - 1) < kTolerance) return rate;
        return 0;
    }

    uint32_t openedRate_ = 0, previousRate_ = 0;
    uint64_t frames_ = 0;
    std::optional<Clock::time_point> windowBegan_;
    bool settled_ = false, decided_ = false, heldUp_ = false;
};

} // namespace camel::audio
