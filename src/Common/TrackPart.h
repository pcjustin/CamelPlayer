// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A track that is a part of a file, as a CUE sheet cuts one (docs/Plan.md §17.3), named by a path below the file's own:
// `album.flac/#03@264600-529200~13230000` is track 3, the frames from 264600 to 529200 of 13230000; the last track may
// name no end. Whatever opens a track opens such a path as it opens a file.
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>

namespace camel {

struct TrackPart {
    std::filesystem::path file;
    int number = 0;
    uint64_t first = 0;
    std::optional<uint64_t> end; // none: to the file's end
    uint64_t fileFrames = 0;     // the whole file's, which may be an estimate

    std::filesystem::path path() const;
};

// Nothing for the path of a whole file.
std::optional<TrackPart> trackPart(const std::filesystem::path& path);
// The file on the disk that holds the track: `path` itself unless it names a part.
std::filesystem::path audioFileOf(const std::filesystem::path& path);

} // namespace camel
