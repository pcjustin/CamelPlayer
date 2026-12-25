// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace camel::server {

using CueTags = std::map<std::string, std::string>;

struct CueTrack {
    int number = 0;
    size_t file = 0;
    uint64_t start = 0;
    bool startInFrames = false;
    bool audio = true;
    CueTags tags;
};

struct CueSheet {
    std::vector<std::string> files;
    std::vector<CueTrack> tracks;
    CueTags tags;
};

CueSheet parseCue(std::string_view utf8);

std::string cueTextOfFlacBlock(const std::vector<uint8_t>& block);

struct CuePart {
    const CueTrack* track = nullptr;
    uint64_t first = 0;
    std::optional<uint64_t> end;
};

std::vector<CuePart> cueParts(const CueSheet& sheet, size_t file, uint32_t sampleRate, uint64_t frames);

} // namespace camel::server
