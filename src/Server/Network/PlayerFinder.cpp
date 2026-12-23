// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/PlayerFinder.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"
#include "Server/Support/Http.h"

namespace camel::server {

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kDescriptionTimeoutMs = 3000;
constexpr auto kPollSockets = std::chrono::milliseconds(100);
constexpr int kRetryAfterSearches = 10; // an address that did not answer waits this long, as asking it takes seconds
constexpr size_t kMaxRefusedAddresses = 256;
constexpr auto kLookForAddresses = std::chrono::seconds(1);
constexpr size_t kKeptLocations = 3; // a silent player is asked at each, which takes seconds when it is gone

std::optional<upnp::PlayerDescription> fetchDescription(const std::string& location, bool loopback) {
    if (!upnp::isLanUrl(location, loopback)) return std::nullopt;
    try {
        const auto reply = http::send("GET", location, "", "", kDescriptionTimeoutMs, upnp::kMaxMessageBytes);
        if (reply.status == 200) return upnp::parseDescription(reply.body, location);
    } catch (const std::exception& e) {
        log::info("network player at %s: %s", location.c_str(), e.what());
    }
    return std::nullopt;
}

} // namespace

struct PlayerFinder::Impl {
    struct Known {
        FoundPlayer player;
        std::vector<std::string> locations; // newest first
        Clock::time_point seen;
    };

    platform::SocketsInUse sockets;
    FinderOptions options;
    std::function<void()> onChange;
    platform::Socket searcher = platform::kNoSocket, listener = platform::kNoSocket;
    uint16_t boundNotifyPort = 0;
    mutable std::mutex mutex;
    std::vector<Known> known;
    // Answers whose description did not hold their UDN, by location and UDN, as one description can serve two devices;
    // only the finder's thread.
    std::map<std::pair<std::string, std::string>, Clock::time_point> refused;
    std::atomic<bool> stopping = false, searchWanted = true;
    std::thread thread;

    // Players answer on this machine itself only when it is where they are looked for.
    bool loopback() const {
        const auto address = platform::ipv4FromText(options.searchHost);
        return address && address->isLoopback();
    }

    Impl(FinderOptions finderOptions, std::function<void()> changed)
        : options(std::move(finderOptions)), onChange(std::move(changed)) {
        searcher = platform::openUdp();
        if (const auto bindError = platform::bindTo(searcher, {})) log::warn("network players: cannot search (%u)", *bindError);

        listener = platform::openUdp();
        platform::sharePort(listener);
        if (const auto bindError = platform::bindTo(listener, {.port = options.notifyPort}))
            log::warn("network players: cannot listen for announcements (%u)", *bindError);
        boundNotifyPort = platform::boundTo(listener).value_or(platform::Endpoint{.port = options.notifyPort}).port;
        thread = std::thread([this] { run(); });
    }

    ~Impl() {
        stopping = true;
        thread.join();
        platform::closeSocket(searcher);
        platform::closeSocket(listener);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    platform::Ipv4 searchAddress() const { return platform::ipv4FromText(options.searchHost).value_or(platform::Ipv4{}); }

    void sendSearch() {
        const auto address = searchAddress();
        // An interface may have come since the last search; one joined already refuses, which does no harm.
        if (options.notifyPort != 0)
            for (const auto local : options.addresses()) platform::joinGroup(listener, address, local);
        const auto searchOn = [&](uint16_t port) {
            for (const auto& request : upnp::searchRequests(options.searchHost, options.searchPort))
                platform::sendTo(searcher, request, {address, port});
        };
        searchOn(options.searchPort);
        for (const uint16_t port : options.moreSearchPorts) searchOn(port);
        if (!address.isMulticast()) return; // a test's unicast address
        for (const auto local : options.addresses()) {
            platform::multicastThrough(searcher, local);
            searchOn(options.searchPort);
        }
    }

    void changed() {
        if (onChange) onChange();
    }

    void forget(const std::string& udn) {
        size_t removed = 0;
        {
            std::scoped_lock lock(mutex);
            removed = std::erase_if(known, [&](const Known& k) { return k.player.description.udn == udn; });
        }
        if (removed) changed();
    }

    void remember(const upnp::SsdpMessage& message) {
        {
            std::scoped_lock lock(mutex);
            const auto found =
                std::ranges::find_if(known, [&](const Known& k) { return k.player.description.udn == message.udn; });
            if (found != known.end()) {
                found->seen = Clock::now();
                if (std::ranges::find(found->locations, message.location) != found->locations.end()) return;
            }
        }
        const std::pair answer{message.location, message.udn};
        if (const auto failed = refused.find(answer);
            failed != refused.end() && Clock::now() - failed->second < kRetryAfterSearches * options.searchInterval)
            return;
        // Outside the lock, as a player that does not answer takes seconds.
        auto description = fetchDescription(message.location, loopback());
        if (!description || description->udn != message.udn) {
            if (refused.size() >= kMaxRefusedAddresses) refused.clear();
            refused[answer] = Clock::now();
            return;
        }
        refused.erase(answer);
        const std::string mac = options.macOf ? options.macOf(message.location) : arpMacOf(message.location);
        {
            std::scoped_lock lock(mutex);
            auto found = std::ranges::find_if(known, [&](const Known& k) { return k.player.description.udn == message.udn; });
            if (found == known.end()) found = known.insert(known.end(), Known{});
            // A lookup that finds none at another address leaves the MAC found before.
            found->player = {std::move(*description), message.location, mac.empty() ? found->player.mac : mac};
            found->locations.insert(found->locations.begin(), message.location);
            if (found->locations.size() > kKeptLocations) found->locations.resize(kKeptLocations);
            found->seen = Clock::now();
        }
        changed();
    }

    void receive(platform::Socket from) {
        char buffer[8192];
        const int length = platform::receiveSome(from, buffer, sizeof(buffer));
        if (length <= 0) return;
        const auto message = upnp::parseSsdp(std::string_view(buffer, size_t(length)), loopback());
        if (!message) return;
        if (message->kind == upnp::SsdpKind::ByeBye)
            forget(message->udn);
        else
            remember(*message);
    }

    // A player that stopped answering searches is asked directly, at any address it has had, before it is forgotten.
    void checkSilentPlayers() {
        std::vector<Known> silent;
        const auto limit = Clock::now() - 2 * options.searchInterval;
        {
            std::scoped_lock lock(mutex);
            std::ranges::copy_if(known, std::back_inserter(silent), [&](const Known& k) { return k.seen < limit; });
        }
        for (const auto& player : silent) {
            std::optional<upnp::PlayerDescription> description;
            std::string location;
            for (const auto& candidate : player.locations) {
                description = fetchDescription(candidate, loopback());
                if (description) {
                    location = candidate;
                    break;
                }
            }
            const auto& udn = player.player.description.udn;
            if (!description || description->udn != udn) {
                forget(udn);
                continue;
            }
            bool moved = false;
            {
                std::scoped_lock lock(mutex);
                const auto found = std::ranges::find_if(known, [&](const Known& k) { return k.player.description.udn == udn; });
                if (found != known.end()) {
                    found->seen = Clock::now();
                    moved = found->player.location != location;
                    const std::string mac = found->player.mac;
                    found->player = {std::move(*description), location, mac};
                }
            }
            if (moved) changed();
        }
    }

    void run() {
        auto nextSearch = Clock::now(), nextLook = nextSearch;
        std::vector<platform::Ipv4> addresses;
        while (!stopping) {
            // Woken from sleep, the computer may have no network yet: the players are searched for once it is back, and
            // none is forgotten before.
            if (Clock::now() >= nextLook) {
                nextLook = Clock::now() + kLookForAddresses;
                if (auto now = options.addresses(); now != addresses) {
                    addresses = std::move(now);
                    nextSearch = Clock::now();
                }
            }
            if (searchWanted.exchange(false) || Clock::now() >= nextSearch) {
                sendSearch();
                if (!addresses.empty()) checkSilentPlayers();
                nextSearch = Clock::now() + options.searchInterval;
            }
            for (const platform::Socket from : platform::pollReadable({searcher, listener}, kPollSockets)) receive(from);
        }
    }
};

std::string arpMacOf(const std::string& location) {
    const auto start = location.find("://");
    if (start == std::string::npos) return {};
    const std::string rest = location.substr(start + 3);
    const std::string host = rest.substr(0, rest.find_first_of(":/"));
    const auto address = platform::ipv4FromText(host);
    if (!address) return {};
    std::string mac;
    for (const uint8_t byte : platform::hardwareAddressOf(*address)) {
        char part[4];
        std::snprintf(part, sizeof(part), mac.empty() ? "%02x" : ":%02x", byte);
        mac += part;
    }
    return mac;
}

PlayerFinder::PlayerFinder(FinderOptions options, std::function<void()> onChange)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(onChange))) {}

PlayerFinder::~PlayerFinder() = default;

std::vector<FoundPlayer> PlayerFinder::players() const {
    std::scoped_lock lock(impl_->mutex);
    std::vector<FoundPlayer> players;
    players.reserve(impl_->known.size());
    for (const auto& known : impl_->known) players.push_back(known.player);
    return players;
}

void PlayerFinder::search() {
    impl_->searchWanted = true;
}

uint16_t PlayerFinder::notifyPort() const {
    return impl_->boundNotifyPort;
}

} // namespace camel::server
