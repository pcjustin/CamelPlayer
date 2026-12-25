// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <optional>

namespace camel::audio {

struct PlayerLevel {
    uint32_t level = 0;
    bool muted = false;
    std::optional<double> db;
    bool operator==(const PlayerLevel&) const = default;
};

class OwnVolume {
public:
    virtual ~OwnVolume() = default;
    virtual std::optional<PlayerLevel> current() const = 0;
    virtual void setLevel(uint32_t level) = 0;
    virtual void setMuted(bool muted) = 0;
};

} // namespace camel::audio
