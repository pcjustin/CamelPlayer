// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// CUE sheets (docs/Plan.md §17.3): text that cuts audio files into tracks, from a `.cue` or a file's own tags.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace camel::server {

using CueTags = std::map<std::string, std::string>; // by TagLib property name

struct CueTrack {
    int number = 0;     // as the sheet numbers it
    size_t file = 0;    // of CueSheet::files, the one its INDEX 01 is in
    uint64_t start = 0; // INDEX 01: 75ths of a second, or frames
    bool startInFrames = false;
    bool audio = true;
    CueTags tags;
};

struct CueSheet {
    std::vector<std::string> files; // as the sheet names them
    std::vector<CueTrack> tracks;   // those with an INDEX 01
    CueTags tags;                   // of the album
};

// Lines it cannot read are passed over; a text that is no sheet gives no tracks.
CueSheet parseCue(std::string_view utf8);

// A FLAC file's CUESHEET block as a sheet's text, or nothing when it has no tracks. Its offsets are frames, which the
// text gives as `INDEX 01 @12345`.
std::string cueTextOfFlacBlock(const std::vector<uint8_t>& block);

struct CuePart {
    const CueTrack* track = nullptr; // of the sheet
    uint64_t first = 0;
    std::optional<uint64_t> end; // none for the last
};

// The tracks `file` is cut into, each from its INDEX 01 to the next one's; nothing when they do not fit a file of
// `frames` frames.
std::vector<CuePart> cueParts(const CueSheet& sheet, size_t file, uint32_t sampleRate, uint64_t frames);

} // namespace camel::server
