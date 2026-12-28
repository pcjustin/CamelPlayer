// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "Server/Library/LibraryViews.h"

namespace ui {

// The reads of a folder tree's folders, made off the UI thread: start() before a read, and current() as its result
// comes, to tell whether it may list its rows. Only a folder's last read does, as one opened, closed and opened again
// while the library is busy has two on their way.
class TreeReads {
public:
    uint64_t start(int64_t folder) { return ++reads_[folder]; }
    bool current(int64_t folder, uint64_t read) const {
        const auto found = reads_.find(folder);
        return found != reads_.end() && found->second == read;
    }

private:
    std::unordered_map<int64_t, uint64_t> reads_;
};

struct TreeLine {
    std::variant<camel::server::LibraryFolderEntry, camel::server::LibraryTrackRow> entry;
    int depth = 0;
    bool open = false;
};

using FolderTracks = std::unordered_map<int64_t, std::vector<camel::server::LibraryTrackRow>>;

struct TreeLines {
    std::vector<TreeLine> lines;
    FolderTracks tracks;
};

using BrowseFolder = std::function<camel::server::LibraryFolderListing(std::optional<int64_t>)>;

inline void readTree(TreeLines& tree, std::optional<int64_t> folder, int depth, const std::set<int64_t>& open,
                     const BrowseFolder& browse) {
    auto listing = browse(folder);
    for (auto& child : listing.folders) {
        const int64_t id = child.id;
        const bool opened = open.contains(id);
        tree.lines.push_back({std::move(child), depth, opened});
        if (opened) readTree(tree, id, depth + 1, open, browse);
    }
    if (!folder) return;
    for (const auto& track : listing.tracks) tree.lines.push_back({track, depth});
    tree.tracks[*folder] = std::move(listing.tracks);
}

} // namespace ui
