// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "NowPlaying.h"
#include "Server/Api/ServerApi.h"

namespace ui {

inline bool errorIsTheSkips(const camel::server::PlaybackSnapshot& playback) {
    return playback.skipped && playback.error == playback.skipped->code && playback.errorDetail == playback.skipped->detail;
}

inline std::optional<std::wstring> refusedFormat(const camel::server::TrackSkipped& skipped) {
    if (skipped.code != camel::audio::ErrorCode::FormatNotSupported || !skipped.format || !skipped.source) return std::nullopt;
    return nowPlayingFormat(*skipped.format, *skipped.source, std::nullopt) + L" · " + std::to_wstring(skipped.source->channels) +
           L" ch";
}

class SkipsTold {
public:
    bool take(const std::string& zone, const camel::server::PlaybackSnapshot& playback) {
        if (zone != zone_) {
            zone_ = zone;
            told_.reset();
        }
        const uint64_t serial = playback.skipped ? playback.skipped->serial : 0;
        const uint64_t before = told_.value_or(errorIsTheSkips(playback) ? 0 : serial);
        told_ = serial;
        return playback.skipped && serial != before;
    }

private:
    std::string zone_;
    std::optional<uint64_t> told_;
};

} // namespace ui
