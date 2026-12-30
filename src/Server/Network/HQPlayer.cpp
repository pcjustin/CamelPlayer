// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/HQPlayer.h"
#include "Common/platform/DecimalNumber.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <format>
#include <mutex>
#include <thread>
#include <vector>

#include "Common/AudioTypes.h"
#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"

namespace camel::server::hqplayer {

namespace {

using Clock = std::chrono::steady_clock;
using audio::Error;
using audio::ErrorCode;

constexpr auto kPollSockets = std::chrono::milliseconds(100);
constexpr std::string_view kDeclaration = "<?xml";

bool equalsNoCase(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
}

double number(const upnp::XmlNode& node, const char* name) {
    const auto found = node.attributes.find(name);
    if (found == node.attributes.end()) return 0.0;
    double value = 0.0;
    platform::decimalFromChars(found->second.data(), found->second.data() + found->second.size(), value);
    return value;
}

std::string text(const upnp::XmlNode& node, const char* name) {
    const auto found = node.attributes.find(name);
    return found == node.attributes.end() ? std::string() : found->second;
}

// Where a whole document ends in `buffer`, which starts with one; npos while it is still arriving.
size_t documentEnd(std::string_view buffer) {
    const size_t declarationEnd = buffer.find("?>");
    if (declarationEnd == std::string_view::npos) return std::string_view::npos;
    int depth = 0;
    bool rootSeen = false;
    size_t at = declarationEnd + 2;
    while ((at = buffer.find('<', at)) != std::string_view::npos) {
        if (at + 1 >= buffer.size()) return std::string_view::npos;
        const char kind = buffer[at + 1];
        if (kind == '?' || kind == '!') {
            const size_t end = buffer.find('>', at);
            if (end == std::string_view::npos) return std::string_view::npos;
            at = end + 1;
            continue;
        }
        char quote = 0;
        size_t end = at + 1;
        for (; end < buffer.size(); ++end) {
            const char c = buffer[end];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (end >= buffer.size()) return std::string_view::npos;
        if (kind == '/')
            --depth;
        else if (buffer[end - 1] != '/')
            ++depth;
        rootSeen = true;
        at = end + 1;
        if (rootSeen && depth <= 0) return at;
    }
    return std::string_view::npos;
}

std::string elementName(std::string_view command) {
    const size_t start = command.find('<');
    if (start == std::string_view::npos) return {};
    const size_t end = command.find_first_of(" />\t\r\n", start + 1);
    return std::string(command.substr(start + 1, end == std::string_view::npos ? std::string_view::npos : end - start - 1));
}

std::vector<platform::HostAddress> resolve(const std::string& host, uint16_t port) {
    return platform::resolveForTcp(equalsNoCase(host, "localhost") ? std::string("127.0.0.1") : host, port);
}

enum class Connected : uint8_t { Yes, Refused, TimedOut, NoAddress };

// A connection within `timeout`, to the first of the host's addresses that takes it.
Connected connectTo(const std::string& host, uint16_t port, std::chrono::milliseconds timeout, platform::Socket& out) {
    const auto addresses = resolve(host, port);
    if (addresses.empty()) return Connected::NoAddress;
    bool refused = false;
    for (const auto& address : addresses) {
        const platform::Socket s = platform::openTcpFor(address);
        if (s == platform::kNoSocket) continue;
        const auto reach = platform::connectWithin(s, address, timeout);
        if (reach == platform::Reach::Connected) {
            platform::setBlocking(s, true);
            platform::keepAlive(s);
            platform::sendWithoutDelay(s);
            out = s;
            return Connected::Yes;
        }
        refused = refused || reach == platform::Reach::Refused;
        platform::closeSocket(s);
    }
    return refused ? Connected::Refused : Connected::TimedOut;
}

bool hostCharacter(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte >= 0x80 || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
           std::string_view(".-_:%").find(c) != std::string_view::npos;
}

} // namespace

std::string addressOf(std::string_view host, uint16_t port) {
    if (host.find(':') != std::string_view::npos) return std::format("[{}]:{}", host, port);
    return std::format("{}:{}", host, port);
}

bool splitAddress(std::string_view address, std::string& host, uint16_t& port) {
    size_t colon = 0;
    if (address.starts_with('[')) {
        const size_t close = address.find(']');
        if (close == std::string_view::npos || close + 1 >= address.size() || address[close + 1] != ':') return false;
        host = std::string(address.substr(1, close - 1));
        colon = close + 1;
    } else {
        colon = address.rfind(':');
        if (colon == std::string_view::npos) return false;
        host = std::string(address.substr(0, colon));
    }
    unsigned value = 0;
    const auto digits = address.substr(colon + 1);
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (host.empty() || !std::ranges::all_of(host, hostCharacter)) return false;
    if (error != std::errc() || end != digits.data() + digits.size() || value == 0 || value > 65535) return false;
    port = uint16_t(value);
    return true;
}

bool isLocalHost(std::string_view host) {
    if (equalsNoCase(host, "localhost") || host == "::1") return true;
    const auto address = platform::ipv4FromText(std::string(host));
    if (!address) return false;
    if (address->isLoopback()) return true;
    return std::ranges::any_of(platform::localAddresses(), [&](platform::Ipv4 local) { return local == *address; });
}

std::string ipv4Of(const std::string& host) {
    const platform::SocketsInUse sockets;
    const auto address = platform::resolveIpv4(host);
    return address ? platform::textOf(*address) : std::string();
}

std::vector<std::string> takeDocuments(std::string& buffer) {
    std::vector<std::string> documents;
    while (true) {
        const size_t start = buffer.find(kDeclaration);
        if (start == std::string::npos) {
            const size_t partial = buffer.rfind('<');
            buffer.erase(0, partial == std::string::npos ? buffer.size() : partial);
            break;
        }
        buffer.erase(0, start);
        const size_t end = documentEnd(buffer);
        if (end == std::string::npos) break;
        documents.push_back(buffer.substr(0, end));
        buffer.erase(0, end);
    }
    if (buffer.size() > upnp::kMaxMessageBytes) buffer.clear();
    return documents;
}

Status parseStatus(const upnp::XmlNode& element) {
    Status s;
    s.state = int(number(element, "state"));
    s.track = uint32_t(number(element, "track"));
    s.trackSerial = uint32_t(number(element, "track_serial"));
    s.transportSerial = uint32_t(number(element, "transport_serial"));
    s.tracksTotal = uint32_t(number(element, "tracks_total"));
    s.position = number(element, "position");
    s.length = number(element, "length");
    s.volume = number(element, "volume");
    s.activeRate = uint32_t(number(element, "active_rate"));
    s.activeBits = uint32_t(number(element, "active_bits"));
    s.activeMode = text(element, "active_mode");
    s.activeFilter = text(element, "active_filter");
    s.activeShaper = text(element, "active_shaper");
    return s;
}

std::string discoverRequest() {
    return R"(<?xml version="1.0"?><discover>hqplayer</discover>)";
}

std::optional<Found> parseDiscoverReply(std::string_view datagram, const std::string& host, uint16_t port) {
    const auto root = upnp::parseXml(datagram);
    if (!root) return std::nullopt;
    const auto& reply = *root;
    if (reply.name != "discover" || text(reply, "result") != "OK" || reply.text != "hqplayer") return std::nullopt;
    return Found{addressOf(isLocalHost(host) ? "localhost" : host, port), text(reply, "name"), text(reply, "version")};
}

struct Client::Impl {
    platform::SocketsInUse sockets;
    std::string address, host;
    uint16_t port = kDefaultPort;
    std::function<void(const Status&)> onStatus;
    std::function<void()> onLost;
    ClientOptions options;

    std::mutex commandMutex; // one command at a time, a connection made under it
    mutable std::mutex mutex;
    std::condition_variable answered;
    platform::Socket sock = platform::kNoSocket;
    bool broken = false, closing = false;
    std::string waitingFor;
    std::optional<upnp::XmlNode> reply;
    std::optional<Status> last;
    std::atomic<uint64_t> made = 0;
    bool established = false; // the connection has answered, so losing it is news
    std::thread reader;

    Impl(std::string target, std::function<void(const Status&)> statusHandler, std::function<void()> lostHandler,
         ClientOptions clientOptions)
        : address(std::move(target)), onStatus(std::move(statusHandler)), onLost(std::move(lostHandler)), options(clientOptions) {
        if (!splitAddress(address, host, port)) host = address;
    }

    void read(platform::Socket s) {
        std::string buffer;
        char chunk[16384];
        while (true) {
            {
                std::scoped_lock lock(mutex);
                if (closing) return;
            }
            if (platform::pollReadable({s}, kPollSockets).empty()) continue;
            const int length = platform::receiveSome(s, chunk, sizeof(chunk));
            if (length <= 0) {
                bool news = false;
                {
                    std::scoped_lock lock(mutex);
                    news = established && !closing;
                    broken = true;
                }
                answered.notify_all();
                if (news) {
                    log::warn("HQPlayer at %s: the connection closed", address.c_str());
                    if (onLost) onLost();
                }
                return;
            }
            buffer.append(chunk, size_t(length));
            for (const auto& document : takeDocuments(buffer)) {
                const auto root = upnp::parseXml(document);
                if (!root) continue;
                const auto& element = *root;
                std::optional<Status> pushed;
                {
                    std::scoped_lock lock(mutex);
                    if (element.name == "Status") last = pushed = parseStatus(element);
                    if (!waitingFor.empty() && element.name == waitingFor && !reply) reply = element;
                }
                answered.notify_all();
                if (pushed && onStatus) onStatus(*pushed);
            }
        }
    }

    _Requires_lock_held_(commandMutex) void close() {
        {
            std::scoped_lock lock(mutex);
            closing = true;
        }
        if (reader.joinable()) reader.join();
        std::scoped_lock lock(mutex);
        if (sock != platform::kNoSocket) platform::closeSocket(sock);
        sock = platform::kNoSocket;
        broken = closing = established = false;
        waitingFor.clear();
        reply.reset();
    }

    _Requires_lock_held_(commandMutex) std::optional<upnp::XmlNode> transact(const std::string& command,
                                                                             std::chrono::milliseconds limit) {
        std::unique_lock lock(mutex);
        if (sock == platform::kNoSocket || broken) return std::nullopt;
        waitingFor = elementName(command);
        reply.reset();
        const std::string document = R"(<?xml version="1.0"?>)" + command + "\n";
        const platform::Socket s = sock;
        lock.unlock();
        if (platform::sendSome(s, document) != int(document.size())) return std::nullopt;
        lock.lock();
        answered.wait_for(lock, limit, [&] { return reply.has_value() || broken; });
        waitingFor.clear();
        auto answer = std::move(reply);
        reply.reset();
        return answer;
    }

    _Requires_lock_held_(commandMutex) bool open() {
        {
            std::scoped_lock lock(mutex);
            if (sock != platform::kNoSocket && !broken) return false;
        }
        close();
        const bool local = isLocalHost(host);
        platform::Socket s = platform::kNoSocket;
        switch (connectTo(host, port, options.connectTimeout, s)) {
        case Connected::Yes:
            break;
        case Connected::NoAddress:
            throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer at {} cannot be found on the network", address));
        case Connected::Refused:
            if (!local)
                throw Error(ErrorCode::AccessDenied,
                            std::format("HQPlayer at {} refused the connection: turn on \"Allow control from network\" in "
                                        "HQPlayer",
                                        address));
            throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer is not running at {}", address));
        case Connected::TimedOut:
            throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer at {} does not answer: is it running?", address));
        }
        {
            std::scoped_lock lock(mutex);
            sock = s;
        }
        reader = std::thread([this, s] { read(s); });
        if (!transact("<GetInfo/>", options.firstReply)) {
            close();
            if (!local)
                throw Error(ErrorCode::AccessDenied,
                            std::format("HQPlayer at {} took the connection but did not answer: turn on \"Allow control "
                                        "from network\" in HQPlayer",
                                        address));
            throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer at {} did not answer", address));
        }
        {
            std::scoped_lock lock(mutex);
            established = true;
        }
        ++made;
        // A restarted HQPlayer keeps its last playlist and fetches its URLs.
        std::vector<const char*> first{R"(<Status subscribe="1"/>)"};
        if (options.clearOnConnect) first.insert(first.begin(), {"<Stop/>", "<PlaylistClear/>"});
        for (const char* command : first)
            if (!transact(command, options.reply)) {
                close();
                throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer at {} stopped answering", address));
            }
        log::info("HQPlayer at %s: connected", address.c_str());
        return true;
    }
};

Client::Client(std::string address, std::function<void(const Status&)> onStatus, std::function<void()> onLost,
               ClientOptions options)
    : impl_(std::make_unique<Impl>(std::move(address), std::move(onStatus), std::move(onLost), options)) {}

Client::~Client() {
    disconnect();
}

void Client::connect() {
    std::scoped_lock command(impl_->commandMutex);
    impl_->open();
}

upnp::XmlNode Client::send(const std::string& command) {
    std::scoped_lock commandLock(impl_->commandMutex);
    for (int attempt = 0; attempt < 2; ++attempt) {
        impl_->open();
        if (auto reply = impl_->transact(command, impl_->options.reply)) return std::move(*reply);
        log::warn("HQPlayer at %s: no reply to %s", impl_->address.c_str(), elementName(command).c_str());
        impl_->close();
    }
    throw Error(ErrorCode::DeviceNotFound, std::format("HQPlayer at {} is not connected", impl_->address));
}

bool Client::ok(const std::string& command) {
    const auto reply = send(command);
    const auto result = reply.attributes.find("result");
    return result != reply.attributes.end() && result->second == "OK";
}

void Client::disconnect() {
    std::scoped_lock command(impl_->commandMutex);
    impl_->close();
}

bool Client::connected() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->sock != platform::kNoSocket && !impl_->broken && impl_->established;
}

std::optional<Status> Client::status() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->last;
}

uint64_t Client::connections() const {
    return impl_->made;
}

struct Finder::Impl {
    struct Known {
        Found found;
        Clock::time_point seen;
    };

    platform::SocketsInUse sockets;
    FinderOptions options;
    std::function<void()> onChange;
    platform::Socket searcher = platform::kNoSocket;
    mutable std::mutex mutex;
    std::vector<Known> known;
    std::vector<std::string> watched, listening;
    std::atomic<bool> stopping = false, searchWanted = true;
    std::thread thread;

    Impl(FinderOptions finderOptions, std::function<void()> changed)
        : options(std::move(finderOptions)), onChange(std::move(changed)) {
        searcher = platform::openUdp();
        if (const auto refused = platform::bindTo(searcher, {})) log::warn("HQPlayer: cannot search (%u)", *refused);
        platform::hearOwnMulticast(searcher);
        thread = std::thread([this] { run(); });
    }

    ~Impl() {
        stopping = true;
        thread.join();
        platform::closeSocket(searcher);
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void sendSearch() {
        const platform::Endpoint target{platform::ipv4FromText(options.group).value_or(platform::Ipv4{}), options.port};
        const std::string request = discoverRequest();
        platform::sendTo(searcher, request, target);
        if (!target.address.isMulticast()) return; // a test's unicast address
        for (const auto local : platform::localAddresses()) {
            platform::multicastThrough(searcher, local);
            platform::sendTo(searcher, request, target);
        }
    }

    void receive() {
        char buffer[4096];
        platform::Endpoint from;
        const int length = platform::receiveFrom(searcher, buffer, sizeof(buffer), from);
        if (length <= 0) return;
        const auto found =
            parseDiscoverReply(std::string_view(buffer, size_t(length)), platform::textOf(from.address), from.port);
        if (!found) return;
        bool changed = false;
        {
            std::scoped_lock lock(mutex);
            const auto same = std::ranges::find(known, found->address, [](const Known& k) { return k.found.address; });
            if (same == known.end()) {
                known.push_back({*found, Clock::now()});
                changed = true;
            } else {
                changed = same->found != *found;
                same->found = *found;
                same->seen = Clock::now();
            }
        }
        if (changed && onChange) onChange();
    }

    void forgetSilent() {
        size_t removed = 0;
        {
            std::scoped_lock lock(mutex);
            const auto limit = Clock::now() - options.forgetAfter;
            removed = std::erase_if(known, [&](const Known& k) { return k.seen < limit; });
        }
        if (removed && onChange) onChange();
    }

    void probeWatched() {
        std::vector<std::string> addresses;
        {
            std::scoped_lock lock(mutex);
            addresses = watched;
        }
        if (options.localPort != 0) {
            const std::string local = addressOf("localhost", options.localPort);
            if (std::ranges::find(addresses, local) == addresses.end()) addresses.push_back(local);
        }
        std::vector<std::string> answering;
        for (const auto& address : addresses)
            if (!stopping && reachable(address, options.probeTimeout)) answering.push_back(address);
        bool changed = false;
        {
            std::scoped_lock lock(mutex);
            changed = listening != answering;
            listening = std::move(answering);
        }
        if (changed && onChange) onChange();
    }

    void run() {
        auto nextSearch = Clock::now();
        while (!stopping) {
            if (searchWanted.exchange(false) || Clock::now() >= nextSearch) {
                forgetSilent();
                sendSearch();
                probeWatched();
                nextSearch = Clock::now() + options.searchInterval;
            }
            if (!platform::pollReadable({searcher}, kPollSockets).empty()) receive();
        }
    }
};

Finder::Finder(FinderOptions options, std::function<void()> onChange)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(onChange))) {}

Finder::~Finder() = default;

std::vector<Found> Finder::found() const {
    std::scoped_lock lock(impl_->mutex);
    std::vector<Found> list;
    list.reserve(impl_->known.size());
    for (const auto& k : impl_->known) list.push_back(k.found);
    for (const auto& address : impl_->listening)
        if (std::ranges::find(list, address, &Found::address) == list.end()) list.push_back({address, {}, {}});
    return list;
}

void Finder::search() {
    impl_->searchWanted = true;
}

void Finder::watch(std::vector<std::string> addresses) {
    std::scoped_lock lock(impl_->mutex);
    if (impl_->watched == addresses) return;
    impl_->watched = std::move(addresses);
    const std::string local = impl_->options.localPort ? addressOf("localhost", impl_->options.localPort) : std::string();
    std::erase_if(impl_->listening, [&](const std::string& a) {
        return a != local && std::ranges::find(impl_->watched, a) == impl_->watched.end();
    });
    impl_->searchWanted = true;
}

bool reachable(const std::string& address, std::chrono::milliseconds timeout) {
    const platform::SocketsInUse sockets;
    std::string host;
    uint16_t port = kDefaultPort;
    if (!splitAddress(address, host, port)) return false;
    platform::Socket s = platform::kNoSocket;
    if (connectTo(host, port, timeout, s) != Connected::Yes) return false;
    platform::closeSocket(s);
    return true;
}

} // namespace camel::server::hqplayer
