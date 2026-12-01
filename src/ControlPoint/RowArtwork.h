// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "Server/Artwork/ArtworkCache.h"

namespace ui {

// Whether a change a row's item raised, by the name of the property, reads the row's artwork again: only a placeholder
// filled with its row, which raises every property at once (""), changes what the artwork shows.
inline bool changesRowArtwork(std::wstring_view property) {
    return property.empty();
}

// The artwork an image of a row shows: an album, folder or track by its id (a track also by its path), an artist by name.
struct RowArtwork {
    camel::server::ArtworkKind kind = camel::server::ArtworkKind::Album;
    int64_t id = 0;
    std::string value;
    bool operator==(const RowArtwork&) const = default;
};

// Whether an image asked for `asked`, shown or still being read, keeps it when its row now wants `wanted`.
inline bool keepsArtwork(const std::optional<RowArtwork>& asked, const std::optional<RowArtwork>& wanted) {
    return asked && asked == wanted;
}

} // namespace ui
