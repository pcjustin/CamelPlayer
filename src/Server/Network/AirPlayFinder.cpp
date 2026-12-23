// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/AirPlayFinder.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"
#include "Server/Network/Rtsp.h"

namespace camel::server {

namespace {

using namespace airplay;
using Clock = std::chrono::steady_clock;

constexpr auto kPollSockets = std::chrono::milliseconds(100);
constexpr int kQueriesInASearch = 3;
constexpr int kSilentSearches = 2; // a service that answered no query for this many searches has gone
constexpr uint8_t kMulticastHops = 255;
constexpr size_t kMostNames = 256; // services and hosts kept, far more than a network has
constexpr size_t kMostQuestions = 50;
constexpr std::string_view kRaopService = "_raop._tcp";
constexpr std::string_view kAirPlayService = "_airplay._tcp";
constexpr int kStatusOk = 200;
constexpr int kStatusUnauthorized = 401;
constexpr int kStatusForbidden = 403;

std::string keyOf(const DnsName& name) {
    std::string key;
    for (const auto& label : name) {
        key += label;
        key += '\0';
    }
    std::ranges::transform(key, key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return key;
}

bool under(const DnsName& instance, const DnsName& service) {
    return instance.size() == service.size() + 1 && keyOf(DnsName(instance.begin() + 1, instance.end())) == keyOf(service);
}

// What the status of a request says about the receiver; other answers, such as being busy, say nothing.
std::optional<Support> verdictOf(int status) {
    if (status == kStatusForbidden) return Support::Refused;
    if (status == kStatusUnauthorized) return Support::Password;
    if (status == kStatusOk) return Support::Supported;
    return std::nullopt;
}

struct Answer {
    Support support = Support::Supported;
    bool transient = false;
};

struct Waits {
    int request = 0, user = 0; // for ANNOUNCE, which a Mac answers once its user accepts CamelPlayer
};

// What OPTIONS says and, for a session, what ANNOUNCE says after it.
std::optional<Support> askOn(RtspClient& client, const Receiver& receiver, bool session, Waits waits, bool& optionsRefused) {
    const auto options = verdictOf(client.request("OPTIONS", "*").status);
    optionsRefused = options == Support::Refused;
    // ANNOUNCE is AirPlay 1's: one played over AirPlay 2 is asked for a session when it plays.
    if (!session || options != Support::Supported || receiver.airplay2) return options;
    const auto description = sessionDescription(client.localAddress(), receiver.address, client.session());
    client.setTimeout(waits.user);
    const auto announced = verdictOf(client.request("ANNOUNCE", client.url(), "application/sdp", description).status);
    client.setTimeout(waits.request);
    if (announced == Support::Supported) client.request("TEARDOWN", client.url());
    return announced;
}

// What a receiver that does not take an unpaired sender needs from the user.
Support pairingWanted(const Receiver& receiver) {
    return receiver.asksPassword ? Support::Password : receiver.asksCode ? Support::Code : Support::Refused;
}

std::optional<Answer> ask(const Receiver& receiver, bool session, Waits waits, AirPlayPairings* pairings) {
    try {
        bool optionsRefused = false;
        if (pairings && pairings->find(receiver.id)) {
            RtspClient client(receiver.address, receiver.port, waits.request);
            // One that no longer takes what it was paired with asks for it again.
            if (pairFor(client, receiver, pairings) != PairOutcome::Paired) return Answer{pairingWanted(receiver)};
            const auto verdict = askOn(client, receiver, session, waits, optionsRefused);
            return verdict ? std::optional(Answer{*verdict}) : std::nullopt;
        }
        {
            RtspClient client(receiver.address, receiver.port, waits.request);
            const auto plain = askOn(client, receiver, session, waits, optionsRefused);
            if (!optionsRefused) return plain ? std::optional(Answer{*plain}) : std::nullopt;
        }
        // One that refuses even OPTIONS may take a session once paired.
        RtspClient paired(receiver.address, receiver.port, waits.request);
        if (paired.pairTransiently() != PairOutcome::Paired) return Answer{pairingWanted(receiver)};
        const auto after = askOn(paired, receiver, session, waits, optionsRefused);
        if (!after) return std::nullopt;
        return Answer{*after, *after == Support::Supported};
    } catch (const std::exception& e) {
        log::info("AirPlay receiver at %s: %s", receiver.address.c_str(), e.what());
    }
    return std::nullopt;
}

// What a verdict holds for: a receiver that turns its password or code on or off is asked again.
std::string askedAt(const Receiver& receiver) {
    return std::format("{}:{} {} password={} code={}", receiver.address, receiver.port, receiver.version, receiver.asksPassword,
                       receiver.asksCode);
}

} // namespace

struct AirPlayFinder::Impl {
    struct Service {
        DnsName name;
        uint16_t port = 0;
        std::string host;
        TxtRecord txt;
        Clock::time_point seen;
    };
    struct Verdict {
        std::string asked; // the address and version it holds for
        Support support = Support::Supported;
        bool transient = false;
    };

    platform::SocketsInUse sockets;
    AirPlayFinderOptions options;
    std::function<void()> onChange;
    platform::Socket udp = platform::kNoSocket;
    platform::Socket group = platform::kNoSocket; // on the group's port, shared with Windows' own responder
    DnsName raopService = serviceName(kRaopService);
    DnsName airplayService = serviceName(kAirPlayService);
    // A host on several networks answers from each with its own address: the one in use stays while the host gave it in
    // this search or the last one.
    struct Host {
        std::string address;
        std::set<std::string> thisSearch, lastSearch;
    };
    // Only the finder's thread.
    std::map<std::string, Service> services; // by name
    std::map<std::string, Host> hosts;       // by host name
    // Only the asking thread.
    std::map<std::string, std::string> lastAsked; // by receiver
    std::map<std::string, uint64_t> changesAsked; // by receiver, `settingChanges` as it was last asked
    mutable std::mutex mutex;
    std::map<std::string, Verdict> verdicts; // by receiver
    // By receiver, each other setting it announced, even one it went back to before the asking thread looked again.
    std::map<std::string, uint64_t> settingChanges;
    std::atomic<bool> verdictsChanged = false;
    std::vector<Receiver> known;
    std::set<std::string> toCheck;
    std::set<std::string> checking; // asked for a session now, or about to be
    std::set<std::string> pairedNow;
    std::atomic<bool> stopping = false, searchWanted = false;
    std::thread thread;
    // Receivers are asked on a thread of their own: a Mac holds its answer for up to 20 s while its user decides, and the
    // search goes on meanwhile.
    std::thread asker;

    Impl(AirPlayFinderOptions finderOptions, std::function<void()> changed)
        : options(std::move(finderOptions)), onChange(std::move(changed)) {
        udp = platform::openUdp();
        if (const auto refused = platform::bindTo(udp, {})) log::warn("AirPlay receivers: cannot search (%u)", *refused);
        platform::setMulticastHops(udp, kMulticastHops);
        if (options.groupPort) openGroup();
        thread = std::thread([this] { run(); });
        asker = std::thread([this] {
            while (!stopping) {
                askReceivers();
                std::this_thread::sleep_for(kPollSockets);
            }
        });
    }

    ~Impl() {
        stopping = true;
        thread.join();
        asker.join();
        platform::closeSocket(udp);
        if (group != platform::kNoSocket) platform::closeSocket(group);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    // A responder need not send a service's details with its name, so what is still missing is asked for by name.
    std::vector<DnsQuestion> questions() const {
        std::vector<DnsQuestion> list = {{raopService, DnsType::Ptr}, {airplayService, DnsType::Ptr}};
        for (const auto& [key, service] : services) {
            if (list.size() >= kMostQuestions) break; // all in one datagram
            if (service.host.empty()) list.push_back({service.name, DnsType::Srv});
            if (service.txt.empty()) list.push_back({service.name, DnsType::Txt});
        }
        return list;
    }

    std::vector<platform::Ipv4> interfacesWithLoopback() const {
        auto interfaces = options.addresses();
        interfaces.push_back(platform::kLoopbackAddress);
        return interfaces;
    }

    // Listens for answers and announcements sent to the group.
    void openGroup() {
        group = platform::openUdp();
        platform::sharePort(group);
        if (const auto refused = platform::bindTo(group, {.port = options.groupPort})) {
            log::warn("AirPlay receivers: cannot listen on the mDNS group's port (%u)", *refused);
            platform::closeSocket(group);
            group = platform::kNoSocket;
            return;
        }
        platform::setMulticastHops(group, kMulticastHops);
    }

    // The same questions from the group's port, to the group, answered to the group.
    void sendGroupQuery() {
        if (group == platform::kNoSocket) return;
        const std::string message = queryMessage(questions(), false);
        const platform::Endpoint target{platform::ipv4FromText(options.groupHost).value_or(platform::Ipv4{}), options.groupPort};
        for (const auto local : interfacesWithLoopback()) {
            // An interface may have come since the last search; one joined already refuses, which does no harm.
            platform::joinGroup(group, target.address, local);
            platform::multicastThrough(group, local);
            platform::sendTo(group, message, target);
        }
    }

    void sendQuery() {
        sendGroupQuery();
        const std::string message = queryMessage(questions());
        const platform::Endpoint target{platform::ipv4FromText(options.queryHost).value_or(platform::Ipv4{}), options.queryPort};
        if (!target.address.isMulticast()) { // a test's unicast address
            platform::sendTo(udp, message, target);
            return;
        }
        for (const auto local : options.addresses()) {
            platform::multicastThrough(udp, local);
            platform::sendTo(udp, message, target);
        }
    }

    Service* serviceFor(const DnsName& name) {
        if (!under(name, raopService) && !under(name, airplayService)) return nullptr;
        const std::string key = keyOf(name);
        if (services.size() >= kMostNames && !services.contains(key)) return nullptr;
        Service& service = services[key];
        service.name = name;
        service.seen = Clock::now();
        return &service;
    }

    // The host `name`, or none when a flood of made-up ones leaves it no place.
    Host* hostFor(const std::string& name) {
        if (hosts.size() >= kMostNames && !hosts.contains(name)) {
            std::set<std::string> named;
            for (const auto& [key, service] : services) named.insert(service.host);
            std::erase_if(hosts, [&](const auto& host) { return !named.contains(host.first); });
            if (hosts.size() >= kMostNames) return nullptr;
        }
        return &hosts[name];
    }

    void apply(const std::vector<DnsRecord>& records) {
        for (const auto& record : records) {
            if (record.type == DnsType::Ptr) {
                serviceFor(record.target);
            } else if (record.type == DnsType::Srv) {
                if (auto* service = serviceFor(record.name)) {
                    service->port = record.port;
                    service->host = keyOf(record.target);
                }
            } else if (record.type == DnsType::Txt) {
                if (auto* service = serviceFor(record.name)) service->txt = record.txt;
            } else if (!record.address.starts_with("169.254.")) {
                auto* kept = hostFor(keyOf(record.name));
                if (!kept) continue;
                auto& host = *kept;
                host.thisSearch.insert(record.address);
                if (host.address.empty() || (!host.thisSearch.contains(host.address) && !host.lastSearch.contains(host.address)))
                    host.address = record.address;
            }
        }
    }

    // Each receiver by its RAOP service, with its _airplay._tcp record, and those that announce _airplay._tcp alone.
    std::vector<Announced> announced() const {
        std::map<std::string, const Service*> airplayServices;
        for (const auto& [key, service] : services)
            if (const auto id = service.txt.find("deviceid"); under(service.name, airplayService) && id != service.txt.end())
                airplayServices[deviceIdFrom(id->second)] = &service;
        std::vector<Announced> found;
        std::set<std::string> withRaop;
        for (const auto& [key, service] : services) {
            const auto host = hosts.find(service.host);
            const auto name = parseRaopName(service.name.front());
            if (!under(service.name, raopService) || !name || !service.port || service.txt.empty() || host == hosts.end())
                continue;
            Announced receiver{name->first, name->second, host->second.address, service.port, service.txt, {}};
            if (const auto airplay = airplayServices.find(name->first); airplay != airplayServices.end())
                receiver.airplay = airplay->second->txt;
            withRaop.insert(name->first);
            found.push_back(std::move(receiver));
        }
        for (const auto& [id, service] : airplayServices) {
            const auto host = hosts.find(service->host);
            if (withRaop.contains(id) || !service->port || host == hosts.end()) continue;
            found.push_back({id, service->name.front(), host->second.address, service->port, {}, service->txt});
        }
        return found;
    }

    void update() {
        verdictsChanged = false;
        std::erase_if(services, [&](const auto& entry) {
            return Clock::now() - entry.second.seen > kSilentSearches * options.searchInterval;
        });
        auto receivers = receiversFrom(announced());
        {
            std::scoped_lock lock(mutex);
            for (auto& receiver : receivers) {
                const auto before = std::ranges::find(known, receiver.id, &Receiver::id);
                if (before != known.end() && askedAt(*before) != askedAt(receiver)) ++settingChanges[receiver.id];
                const auto verdict = verdicts.find(receiver.id);
                if (verdict != verdicts.end() && verdict->second.asked == askedAt(receiver) &&
                    (receiver.support == Support::Supported || receiver.support == Support::Password)) {
                    receiver.support = verdict->second.support;
                    receiver.transient = verdict->second.transient;
                }
            }
            if (receivers == known) return;
            known = std::move(receivers);
        }
        if (onChange) onChange();
    }

    void judge(const Receiver& receiver, bool session) {
        const auto verdict = ask(receiver, session, {options.sessionTimeoutMs, options.userTimeoutMs}, options.pairings.get());
        if (!verdict) return;
        std::scoped_lock lock(mutex);
        verdicts[receiver.id] = {askedAt(receiver), verdict->support, verdict->transient};
        verdictsChanged = true;
    }

    void askReceivers() {
        std::vector<Receiver> receivers;
        std::set<std::string> wanted, paired;
        std::map<std::string, uint64_t> changes;
        {
            std::scoped_lock lock(mutex);
            receivers = known;
            changes = settingChanges;
            wanted.swap(toCheck);
            paired.swap(pairedNow);
            for (const auto& receiver : receivers)
                if (paired.contains(receiver.id))
                    verdicts[receiver.id] = {askedAt(receiver), Support::Supported, receiver.transient};
        }
        if (!paired.empty()) verdictsChanged = true;
        for (const auto& receiver : receivers) {
            if (stopping) return;
            const bool session = wanted.contains(receiver.id);
            // What it answered before is asked again when the user asks, as its own setting may have changed since, and
            // once it announces another setting, even one it went back to.
            const bool keptPairing = options.pairings && options.pairings->find(receiver.id);
            const bool judged = [&] {
                std::scoped_lock lock(mutex);
                return verdicts.contains(receiver.id);
            }();
            const bool askable = receiver.support == Support::Supported || keptPairing || (session && judged);
            std::string& last = lastAsked[receiver.id];
            uint64_t& changesBefore = changesAsked[receiver.id];
            const bool unchanged = last == askedAt(receiver) && changesBefore == changes[receiver.id];
            last = askedAt(receiver);
            changesBefore = changes[receiver.id];
            if (askable && (session || !unchanged)) judge(receiver, session);
            if (session) {
                std::scoped_lock lock(mutex);
                checking.erase(receiver.id);
            }
        }
        std::scoped_lock lock(mutex);
        for (const auto& id : wanted)
            if (!toCheck.contains(id)) checking.erase(id); // not found, so not asked
    }

    void run() {
        auto nextQuery = Clock::now();
        int queriesLeft = kQueriesInASearch;
        while (!stopping) {
            if (searchWanted.exchange(false)) {
                nextQuery = Clock::now();
                queriesLeft = kQueriesInASearch;
            }
            if (Clock::now() >= nextQuery) {
                if (queriesLeft == kQueriesInASearch)
                    for (auto& [name, host] : hosts) host.lastSearch = std::exchange(host.thisSearch, {});
                sendQuery();
                nextQuery = Clock::now() + (--queriesLeft > 0 ? options.retryInterval : options.searchInterval);
                if (queriesLeft == 0) queriesLeft = kQueriesInASearch;
                update();
            }
            if (verdictsChanged) update();
            for (const platform::Socket from : platform::pollReadable({udp, group}, kPollSockets)) {
                char buffer[9000];
                const int length = platform::receiveSome(from, buffer, sizeof(buffer));
                if (length <= 0) continue;
                apply(parseRecords(std::string_view(buffer, size_t(length))));
            }
            update();
        }
    }
};

AirPlayFinder::AirPlayFinder(AirPlayFinderOptions options, std::function<void()> onChange)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(onChange))) {}

AirPlayFinder::~AirPlayFinder() = default;

std::vector<airplay::Receiver> AirPlayFinder::receivers() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->known;
}

void AirPlayFinder::search() {
    impl_->searchWanted = true;
}

void AirPlayFinder::check(const std::string& id) {
    std::scoped_lock lock(impl_->mutex);
    impl_->toCheck.insert(id);
    impl_->checking.insert(id);
}

void AirPlayFinder::paired(const std::string& id) {
    std::scoped_lock lock(impl_->mutex);
    impl_->pairedNow.insert(id);
    impl_->toCheck.insert(id);
    impl_->checking.insert(id);
}

bool AirPlayFinder::checking(const std::string& id) const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->checking.contains(id);
}

} // namespace camel::server
