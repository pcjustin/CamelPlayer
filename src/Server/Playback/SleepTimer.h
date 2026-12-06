// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>

namespace camel::server {

enum class SleepKind : uint8_t { AtTime, AfterTrack, AfterAlbum };

struct SleepTimerState {
    SleepKind kind = SleepKind::AtTime;
    int64_t endsAt = 0;
    uint64_t entry = 0;
    bool operator==(const SleepTimerState&) const = default;
};

struct SleepPlayback {
    bool playing = false;
    uint64_t entry = 0;
    bool lastOfAlbum = false;
    double position = 0, total = 0;
};

struct SleepStep {
    double gain = 1.0;
    bool pause = false;
};

template <class Entries>
bool lastOfAlbum(const Entries& entries, uint64_t current, std::optional<uint64_t> upcoming, bool shuffle) {
    const auto at = std::ranges::find_if(entries, [&](const auto& entry) { return entry.id == current; });
    if (at == std::ranges::end(entries)) return false;
    if (at->albumId == 0 || !upcoming) return true;
    const auto next = std::ranges::find_if(entries, [&](const auto& entry) { return entry.id == *upcoming; });
    return next == std::ranges::end(entries) || next == at || next->albumId != at->albumId || (!shuffle && next < at);
}

inline constexpr double kSleepFadeSeconds = 8.0;
inline constexpr double kSleepTrackEndSeconds = 0.25;

inline SleepStep sleepStep(SleepTimerState& state, const SleepPlayback& playback, int64_t nowMs) {
    SleepStep step;
    const auto fading = [&](double left) {
        step.gain = std::clamp(left / kSleepFadeSeconds, 0.0, 1.0);
        step.pause = left <= 0;
    };
    if (state.kind == SleepKind::AtTime) {
        fading(double(state.endsAt - nowMs) / 1000.0);
        return step;
    }
    if (state.kind == SleepKind::AfterTrack && !state.entry && playback.playing) state.entry = playback.entry;
    if (state.kind == SleepKind::AfterAlbum && !state.entry && playback.lastOfAlbum) state.entry = playback.entry;
    if (!state.entry) return step;
    if (playback.entry != state.entry) {
        step.gain = 0;
        step.pause = true;
        return step;
    }
    if (playback.total > 0) fading(playback.total - playback.position - kSleepTrackEndSeconds);
    return step;
}

} // namespace camel::server
