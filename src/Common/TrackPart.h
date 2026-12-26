// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>

namespace camel {

struct TrackPart {
    std::filesystem::path file;
    int number = 0;
    uint64_t first = 0;
    std::optional<uint64_t> end;
    uint64_t fileFrames = 0;

    std::filesystem::path path() const;
};

std::optional<TrackPart> trackPart(const std::filesystem::path& path);
std::filesystem::path audioFileOf(const std::filesystem::path& path);

} // namespace camel
