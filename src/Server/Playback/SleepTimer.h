// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The sleep timer (OP-R151): a zone pauses after its track, after its album or at a time, fading out over its last
// seconds through the output's own volume where CamelPlayer sets one. It pauses rather than stops, so the queue stays.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>

namespace camel::server {

enum class SleepKind : uint8_t { AtTime, AfterTrack, AfterAlbum };

struct SleepTimerState {
    SleepKind kind = SleepKind::AtTime;
    int64_t endsAt = 0; // AtTime: when it pauses, milliseconds since 1970
    // The queue entry it pauses at the end of: the track playing when it was set, or the album's last once it plays;
    // 0 while an album timer waits for that.
    uint64_t entry = 0;
    bool operator==(const SleepTimerState&) const = default;
};

// What the zone plays as the timer looks at it.
struct SleepPlayback {
    bool playing = false;
    uint64_t entry = 0;
    bool lastOfAlbum = false;       // no entry of its album follows it in the queue
    double position = 0, total = 0; // seconds; total 0 while unknown
};

struct SleepStep {
    double gain = 1.0;  // of the output's volume, 1 untouched, down to 0 at the pause
    bool pause = false; // pause now, and the timer ends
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
// A track's end is met this early, before the next track can be heard.
inline constexpr double kSleepTrackEndSeconds = 0.25;

// One look at the zone; an album timer learns its last entry in `state`.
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
    // The track it waited for has ended and another plays, or nothing does.
    if (playback.entry != state.entry) {
        step.gain = 0;
        step.pause = true;
        return step;
    }
    if (playback.total > 0) fading(playback.total - playback.position - kSleepTrackEndSeconds);
    return step;
}

} // namespace camel::server
