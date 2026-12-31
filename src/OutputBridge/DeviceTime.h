// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace camel::audio {

class DeviceTime {
public:
    void restart() noexcept { fresh_.store(true, std::memory_order_release); }

    void reset() noexcept {
        gaps_.store(0, std::memory_order_relaxed);
        longestUs_.store(0, std::memory_order_relaxed);
        restart();
    }

    void took(double sampleTime, size_t frames, uint32_t sampleRate) noexcept {
        const double off = std::abs(sampleTime - next_);
        if (!fresh_.exchange(false, std::memory_order_acq_rel) && off >= 1.0) {
            gaps_.fetch_add(1, std::memory_order_relaxed);
            const auto us = uint64_t(off * 1e6 / sampleRate);
            if (us > longestUs_.load(std::memory_order_relaxed)) longestUs_.store(us, std::memory_order_relaxed);
        }
        next_ = sampleTime + double(frames);
    }

    uint64_t gaps() const noexcept { return gaps_.load(std::memory_order_relaxed); }
    double longestGapMs() const noexcept { return double(longestUs_.load(std::memory_order_relaxed)) / 1000.0; }

private:
    std::atomic<uint64_t> gaps_{0}, longestUs_{0};
    std::atomic<bool> fresh_{true};
    double next_ = 0;
};

} // namespace camel::audio
