// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <algorithm>
#include <string>
#include <vector>

#include "Server/Api/ServerApi.h"
#include "Server/Playback/Outputs.h"

namespace ui {

// A row of the Group zones dialog: an output that may join `zone`, or why it may not.
struct GroupRow {
    camel::server::OutputRow row;
    std::string zone;   // the output's zone ID
    std::string heldBy; // the zone that has its device now, by name; empty when none does
    bool same = false;  // another way to the zone's own device
    bool checked = false;
    bool enabled = false;
};

inline std::vector<GroupRow> groupRows(const camel::server::Snapshot& snapshot, const std::vector<camel::server::OutputRow>& rows,
                                       const camel::server::ZoneSnapshot& zone) {
    using camel::Backend;
    using namespace camel::server;
    const bool local = camel::isLocalOutput(zone.backend);
    const auto member = [local](const ZoneSnapshot& z, const OutputRow& r) {
        if (local)
            return z.id == zoneId(r.backend, r.id) || std::ranges::find(z.playback.members, zoneId(r.backend, r.id),
                                                                        &GroupMemberState::id) != z.playback.members.end();
        return z.output == r.id ||
               std::ranges::find(z.playback.receivers, r.id, &ReceiverState::id) != z.playback.receivers.end();
    };
    // The hardware each plays to, as the Server matches it.
    const std::string own = localDeviceKey(snapshot.devices, zone.backend, zone.output);
    std::vector<GroupRow> out;
    for (const auto& row : rows) {
        if ((local ? !camel::isLocalOutput(row.backend) : row.backend != Backend::AirPlay) || !row.enabled ||
            (row.backend == zone.backend && row.id == zone.output))
            continue;
        GroupRow g;
        g.row = row;
        g.zone = zoneId(row.backend, row.id);
        // Held by a zone that plays on it, or by one holding its device paused, as the Server says of the row's zone.
        auto holder = std::ranges::find_if(snapshot.zones, [&](const ZoneSnapshot& z) {
            return z.id != zone.id && z.playback.state == PlaybackState::Playing && member(z, row);
        });
        if (const auto rowZone = std::ranges::find(snapshot.zones, g.zone, &ZoneSnapshot::id);
            holder == snapshot.zones.end() && rowZone != snapshot.zones.end() && !rowZone->inUseBy.empty() &&
            rowZone->inUseBy != zone.id)
            holder = std::ranges::find(snapshot.zones, rowZone->inUseBy, &ZoneSnapshot::id);
        if (holder != snapshot.zones.end()) g.heldBy = holder->name;
        g.same = local && localDeviceKey(snapshot.devices, row.backend, row.id) == own;
        g.checked = member(zone, row);
        g.enabled = row.connected && (local || row.unsupported.empty()) && g.heldBy.empty() && !g.same;
        out.push_back(std::move(g));
    }
    return out;
}

} // namespace ui
