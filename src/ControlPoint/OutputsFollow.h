// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <cstdint>
#include <utility>

#include "Server/Api/ServerApi.h"

namespace ui {

enum class OutputsRefill : uint8_t { Outputs, Settings };

inline OutputsRefill followServerOutputs(camel::server::SettingsDto& target, const camel::server::SettingsDto& server) {
    const bool moved = server.backend != target.backend || server.followedDefault != target.followedDefault;
    const bool parameters = moved || server.wasapi != target.wasapi || server.asio != target.asio || server.ks != target.ks ||
                            server.coreaudio != target.coreaudio || server.volume.mode != target.volume.mode;
    if (moved) {
        auto presets = std::move(target.eq.presets);
        target.eq = server.eq;
        target.eq.presets = std::move(presets);
        target.crossfeed = server.crossfeed;
        target.convolution = server.convolution;
        target.dspOrder = server.dspOrder;
        target.replayGain = server.replayGain;
    }
    target.outputs = server.outputs;
    target.followedDefault = server.followedDefault;
    target.backend = server.backend;
    target.wasapi = server.wasapi;
    target.asio = server.asio;
    target.ks = server.ks;
    target.coreaudio = server.coreaudio;
    target.volume.mode = server.volume.mode;
    target.airplay = server.airplay;
    target.airplayGroup = server.airplayGroup;
    return parameters ? OutputsRefill::Settings : OutputsRefill::Outputs;
}

} // namespace ui
