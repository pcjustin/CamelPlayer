// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Saved output parameters the device cannot take (docs/Plan.md §2, M2-R10): the driver's default is used instead, the
// status area shows requested ≠ active, and the saved setting is never overwritten.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace camel::audio {

struct AsioBufferChoice {
    long size = 0;
    bool adjusted = false; // a requested size the driver cannot use
};

// `requested` 0 means the driver's preferred size. A size outside min..max or off the granularity (-1: powers of two)
// is not rounded to a near value: the preferred size is used and reported.
inline AsioBufferChoice asioBufferSize(long requested, long minSize, long maxSize, long preferred, long granularity) {
    if (requested <= 0 || minSize == maxSize) return {preferred, requested > 0 && requested != preferred};
    bool valid = requested >= minSize && requested <= maxSize;
    if (valid && granularity > 0) valid = (requested - minSize) % granularity == 0;
    if (valid && granularity == -1) valid = (requested & (requested - 1)) == 0;
    return valid ? AsioBufferChoice{requested, false} : AsioBufferChoice{preferred, true};
}

struct ChannelChoice {
    int left = 0, right = 1;
    bool adjusted = false;
};

// Zero-based output channels; a pair the driver does not have falls back to channels 1-2.
inline ChannelChoice asioChannels(int left, int right, long outputs) {
    if (left >= 0 && right >= 0 && left < outputs && right < outputs && left != right) return {left, right, false};
    return {0, 1, true};
}

inline std::string requestedVsActive(const char* what, const std::string& requested, const std::string& active) {
    return std::string(what) + ": requested " + requested + ", using " + active;
}

inline constexpr char kNotGapless[] = "this player cannot follow one track with the next without a gap";

struct Adjustment {
    std::string setting; // the key of its text, or of the whole sentence, which has no values
    std::string requested, active;
};

// What an output's adjustment says, for the windows to put into words; nothing for a sentence not known. The device's
// reason in brackets is left out.
inline std::optional<Adjustment> adjustmentOf(const std::string& told) {
    if (told == kNotGapless) return Adjustment{"Adjusted_NotGapless", {}, {}};
    const std::string_view sentence = told;
    constexpr std::pair<std::string_view, const char*> kSettings[] = {
        {"Fixed sample rate", "Settings_FixedRate.Header"},  {"Upsampling", "Settings_FixedRate.Header"},
        {"DSD upsampling", "Settings_DsdUpsampling.Header"}, {"WASAPI period", "Settings_Period.Header"},
        {"WASAPI polling buffer", "Adjusted_PollBuffer"},    {"ASIO buffer", "Adjusted_AsioBuffer"},
        {"ASIO output channels", "Adjusted_AsioChannels"},   {"KS WaveRT buffer", "Adjusted_KsBuffer"},
        {"MMCSS task", "Settings_MmcssTask.Header"},         {"MMCSS priority", "Settings_MmcssPriority.Header"}};
    constexpr std::string_view kRequested = ": requested ", kUsing = ", using ";
    const auto requested = sentence.find(kRequested), active = sentence.find(kUsing);
    if (requested == std::string_view::npos || active == std::string_view::npos || active < requested) return std::nullopt;
    const auto* setting = std::ranges::find(kSettings, sentence.substr(0, requested), &std::pair<std::string_view, const char*>::first);
    if (setting == std::end(kSettings)) return std::nullopt;
    const auto from = requested + kRequested.size();
    const auto used = sentence.substr(active + kUsing.size());
    return Adjustment{setting->second, std::string(sentence.substr(from, active - from)), std::string(used.substr(0, used.find(" (")))};
}

// The key of the text for a value that is a word; empty for a number or a name.
inline std::string adjustmentValueKey(const std::string& value) {
    return value == "none"       ? "Mmcss_Disabled"
           : value == "normal"   ? "Priority_Normal"
           : value == "high"     ? "Priority_High"
           : value == "critical" ? "Priority_Critical"
                                 : "";
}

} // namespace camel::audio
