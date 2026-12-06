// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Engine/SharedLoad.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <utility>

#include "Common/util/Log.h"

namespace camel::audio::load {
namespace {

// After one engine gives way the others take a moment to catch up, so their shortfalls meanwhile ask no more of it.
constexpr auto kSettle = std::chrono::seconds(2);

struct Share {
    std::optional<double> rate;
    std::map<const void*, double> reads;
    bool read = false; // a reader has come: once the last leaves, the share is forgotten
};

struct Player {
    std::chrono::steady_clock::time_point started;
    bool heavy = false;
    std::function<void()> giveWay;
    const void* group = nullptr;
    bool leads = true;
};

// A zone's engines as one: those of a group together, any other engine alone.
struct ZoneLoad {
    std::chrono::steady_clock::time_point started;
    bool heavy = false;
    const std::function<void()>* giveWay = nullptr;
};

struct State {
    std::mutex mutex;
    std::map<std::filesystem::path, Share> shares;
    std::map<const void*, Player> players;
    std::optional<std::chrono::steady_clock::time_point> gaveWay;
};

State& state() {
    static State s;
    return s;
}

} // namespace

void setShareRead(const void* reader, const std::filesystem::path& share, double bytesPerSecond) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    const bool reads = !share.empty() && bytesPerSecond > 0;
    // A share measured for a reader still on its way stays until that reader has come and gone.
    for (auto it = s.shares.begin(); it != s.shares.end();) {
        it->second.reads.erase(reader);
        const bool forgotten = it->second.reads.empty() && (it->second.read || !it->second.rate);
        it = forgotten && !(reads && it->first == share) ? s.shares.erase(it) : std::next(it);
    }
    if (reads) {
        auto& entry = s.shares[share];
        entry.reads[reader] = bytesPerSecond;
        entry.read = true;
    }
}

double othersRead(const void* reader, const std::filesystem::path& share) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    const auto found = s.shares.find(share);
    if (found == s.shares.end()) return 0.0;
    double read = 0.0;
    for (const auto& [other, rate] : found->second.reads)
        if (other != reader) read += rate;
    return read;
}

std::optional<double> shareRate(const std::filesystem::path& share) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    const auto found = s.shares.find(share);
    return found == s.shares.end() ? std::nullopt : found->second.rate;
}

void setShareRate(const std::filesystem::path& share, double bytesPerSecond) {
    if (share.empty()) return;
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    s.shares[share].rate = bytesPerSecond;
}

void setPlaying(const void* engine, bool heavy, const std::function<void()>& giveWay, const void* group, bool leads) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    const auto [player, added] = s.players.try_emplace(engine);
    if (added) player->second.started = std::chrono::steady_clock::now();
    player->second.heavy = heavy;
    player->second.giveWay = giveWay;
    player->second.group = group;
    player->second.leads = leads;
}

void setNotPlaying(const void* engine) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    s.players.erase(engine);
}

Shortfall ranShort(const void* engine) {
    auto& s = state();
    std::scoped_lock lock(s.mutex);
    const auto zoneOf = [](const void* id, const Player& player) { return player.group ? player.group : id; };
    const auto own = s.players.find(engine);
    const void* ownZone = own == s.players.end() ? engine : zoneOf(engine, own->second);
    std::map<const void*, ZoneLoad> zones;
    for (const auto& [id, player] : s.players) {
        const auto [zone, added] = zones.try_emplace(zoneOf(id, player), ZoneLoad{player.started});
        zone->second.started = std::min(zone->second.started, player.started);
        zone->second.heavy = zone->second.heavy || player.heavy;
        // Through its clock, or any member while the clock is not registered.
        if (player.giveWay && (player.leads || !zone->second.giveWay)) zone->second.giveWay = &player.giveWay;
    }
    const bool others = std::ranges::any_of(zones, [&](const auto& zone) { return zone.first != ownZone; });
    const ZoneLoad* last = nullptr;
    for (const auto& [id, zone] : zones)
        if (zone.heavy && (!last || zone.started > last->started)) last = &zone;
    if (!others || !last || !last->giveWay) return Shortfall::Alone;
    const auto now = std::chrono::steady_clock::now();
    if (s.gaveWay && now - *s.gaveWay < kSettle) return Shortfall::GivingWay;
    s.gaveWay = now;
    log::warn("engine: this computer cannot keep up with %zu zones playing; the one started last among those upsampling "
              "pauses",
              zones.size());
    (*last->giveWay)();
    return Shortfall::GivingWay;
}

} // namespace camel::audio::load
