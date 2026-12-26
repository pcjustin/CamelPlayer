// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "Common/AudioFormat.h"

namespace ui {

inline std::wstring formatText(std::optional<camel::audio::AudioFormat> format, int64_t samplesPerSecond, int64_t bitsPerSample,
                               std::optional<uint32_t> bitrateKbps = std::nullopt) {
    using camel::audio::AudioFormat;
    if (format == AudioFormat::Dsd && samplesPerSecond > 0) return L"DSD" + std::to_wstring(samplesPerSecond / 44100);
    const std::string_view name = format ? camel::audio::formatName(*format) : "";
    std::wstring text(name.begin(), name.end());
    if (samplesPerSecond <= 0) return text;
    if (!text.empty()) text += L" · ";
    const bool lossy = format && camel::audio::isLossy(*format);
    if (lossy && bitrateKbps)
        text += std::to_wstring(*bitrateKbps) + L" kbps · ";
    else if (!lossy && bitsPerSample > 0)
        text += std::to_wstring(bitsPerSample) + L"-bit / ";
    if (samplesPerSecond % 1000 == 0) return text + std::format(L"{} kHz", samplesPerSecond / 1000);
    return text + std::format(L"{:.1f} kHz", double(samplesPerSecond) / 1000.0);
}

inline std::wstring decibels(double value, int decimals) {
    return std::format(L"{:+.{}f} dB", value, decimals);
}

inline std::wstring peak(double value) {
    return std::format(L"{:.6f}", value);
}

} // namespace ui
