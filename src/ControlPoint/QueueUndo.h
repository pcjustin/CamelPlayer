// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Server/Api/ServerApi.h"

namespace ui {

// The queue of the zone the window follows as Clear found it, for its Undo.
struct ClearedQueue {
    std::string zone;
    std::vector<camel::server::TrackSource> sources;
    std::vector<bool> automatic; // of each source: autoplay had added it
    uint64_t index = 0;          // of the entry playing or paused, which clearing keeps
    bool kept = false;           // there was one
};

inline ClearedQueue clearedQueue(const camel::server::Snapshot& snapshot) {
    ClearedQueue cleared;
    cleared.zone = snapshot.selectedZone;
    for (const auto& entry : snapshot.queue.entries) {
        if (entry.id == snapshot.queueEntryId) {
            cleared.index = cleared.sources.size();
            cleared.kept = true;
        }
        cleared.sources.push_back(entry.source);
        cleared.automatic.push_back(entry.automatic);
    }
    return cleared;
}

// What Undo sends first: every entry clearing removed comes back after the one it kept, which plays on, or stays
// paused, where it was.
inline std::vector<camel::server::Command> undoCommands(const ClearedQueue& cleared) {
    camel::server::Command restore;
    restore.kind = camel::server::CommandKind::QueueAdd;
    restore.zone = cleared.zone;
    for (size_t i = 0; i < cleared.sources.size(); ++i) {
        if (cleared.kept && i == cleared.index) continue;
        if (cleared.automatic[i]) restore.automatic.push_back(restore.sources.size());
        restore.sources.push_back(cleared.sources[i]);
    }
    if (restore.sources.empty()) return {};
    return {std::move(restore)};
}

// Once the Server shows them, the entries take their places around the one kept; nothing when the queue is not the one
// Undo left, as when another change came in between.
inline std::optional<camel::server::Command> undoReorder(const ClearedQueue& cleared, const camel::server::Snapshot& after) {
    const auto& entries = after.queue.entries;
    if (!cleared.kept || cleared.index == 0 || after.selectedZone != cleared.zone || entries.size() != cleared.sources.size() ||
        entries.front().id != after.queueEntryId || entries.front().source != cleared.sources[cleared.index])
        return std::nullopt;
    camel::server::Command reorder;
    reorder.kind = camel::server::CommandKind::QueueReorder;
    reorder.zone = cleared.zone;
    for (size_t i = 1; i <= cleared.index; ++i) reorder.entryIds.push_back(entries[i].id);
    reorder.entryIds.push_back(entries.front().id);
    for (size_t i = cleared.index + 1; i < entries.size(); ++i) reorder.entryIds.push_back(entries[i].id);
    return reorder;
}

} // namespace ui
