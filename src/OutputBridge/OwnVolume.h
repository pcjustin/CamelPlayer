// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// An output's own volume (docs/Plan.md §6): a network player's, HQPlayer's or a CoreAudio device's.
#pragma once

#include <cstdint>
#include <optional>

namespace camel::audio {

struct PlayerLevel {
    uint32_t level = 0; // on the output's 0-100 scale
    bool muted = false;
    std::optional<double> db; // an output whose volume is in dB (HQPlayer, CoreAudio): the level `level` stands for
    bool operator==(const PlayerLevel&) const = default;
};

// Followed and set without waiting for the output.
class OwnVolume {
public:
    virtual ~OwnVolume() = default;
    virtual std::optional<PlayerLevel> current() const = 0; // nothing while it cannot be read or used
    virtual void setLevel(uint32_t level) = 0;
    virtual void setMuted(bool muted) = 0;
};

} // namespace camel::audio
