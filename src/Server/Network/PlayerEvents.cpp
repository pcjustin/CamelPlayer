// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Network/PlayerEvents.h"
#include "Common/util/AsciiCase.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"
#include "Server/Support/Http.h"

namespace camel::server {

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kNotifyTimeoutMs = 2000;
constexpr auto kNotifyLimit = std::chrono::seconds(5);
// Nothing waits for the answer, which a Linkplay module takes 5 s to give; a subscription left behind just expires.
constexpr int kUnsubscribeTimeoutMs = 300;
constexpr auto kAcceptAgain = std::chrono::milliseconds(10);
constexpr auto kRenewRetry = std::chrono::seconds(10); // after a renewal the player refused or did not answer

uint64_t number(std::string_view text) {
    uint64_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

// The body of a chunked message once its last chunk has come; nothing before, or when it is not chunked as it says.
std::optional<std::string> dechunked(std::string_view data) {
    std::string body;
    size_t at = 0;
    for (;;) {
        const auto lineEnd = data.find("\r\n", at);
        if (lineEnd == std::string_view::npos) return std::nullopt;
        uint64_t size = 0;
        const auto [end, error] = std::from_chars(data.data() + at, data.data() + lineEnd, size, 16);
        if (error != std::errc() || end == data.data() + at) return std::nullopt;
        at = lineEnd + 2;
        if (size == 0) return body;
        if (data.size() - at < 2 || data.size() - at - 2 < size) return std::nullopt;
        body.append(data.substr(at, size_t(size)));
        at += size_t(size) + 2;
    }
}

} // namespace

struct PlayerEvents::Impl {
    struct Subscription {
        std::string kind, eventUrl, sid;
        Clock::time_point renewAt;
    };
    struct Received {
        std::string sid, body;
    };

    platform::SocketsInUse sockets;
    LinkOptions options;
    platform::Socket listener = platform::kNoSocket;
    std::atomic<bool> stoppingListener = false;
    std::string callback;
    // The addresses of the player's event URLs, the only hosts whose NOTIFY is taken; set before the listener runs.
    std::vector<std::string> playerHosts;
    std::vector<Subscription> subscriptions;
    std::mutex mutex; // the queue
    std::deque<Received> received;
    std::thread listening;

    Impl(const upnp::PlayerDescription& player, const std::vector<std::string>& kinds, LinkOptions linkOptions)
        : options(linkOptions) {
        for (const auto& service : player.services)
            if (const auto host = upnp::hostOf(service.eventUrl); !host.empty()) playerHosts.push_back(host);
        openListener(player);
        listening = std::thread([this] { listen(); });
        try {
            for (const auto& kind : kinds) {
                const auto* service = player.service(kind);
                if (!service || service->eventUrl.empty()) continue;
                subscriptions.push_back({kind, service->eventUrl, {}, {}});
                subscribe(subscriptions.back());
            }
            if (subscriptions.empty()) throw std::runtime_error("the player offers no events");
        } catch (...) {
            unsubscribe();
            stopListening();
            throw;
        }
    }

    ~Impl() {
        unsubscribe();
        stopListening();
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void unsubscribe() const {
        for (const auto& subscription : subscriptions) {
            if (subscription.sid.empty()) continue;
            try {
                http::send("UNSUBSCRIBE", subscription.eventUrl, "SID: " + subscription.sid, "", kUnsubscribeTimeoutMs, 4096);
            } catch (const std::exception&) {
                log::info("network player: left a subscription to expire");
            }
        }
    }

    void stopListening() {
        stoppingListener = true;
        platform::closeSocket(listener);
        listening.join();
    }

    void openListener(const upnp::PlayerDescription& player) {
        upnp::Listener bound;
        try {
            bound = upnp::listenFor(player);
        } catch (const upnp::NoRoute&) {
            throw;
        } catch (const std::runtime_error&) {
            throw std::runtime_error("cannot listen for the player's events");
        }
        listener = bound.socket;
        stoppingListener = false;
        callback = bound.base + "/event";
    }

    void subscribe(Subscription& subscription) const {
        const auto reply = http::send("SUBSCRIBE", subscription.eventUrl,
                                      "CALLBACK: <" + callback + ">\r\nNT: upnp:event\r\nTIMEOUT: Second-" +
                                          std::to_string(options.subscribeSeconds),
                                      "", options.requestTimeoutMs, upnp::kMaxMessageBytes);
        const auto sid = http::headerValue(reply.headers, "SID");
        if (reply.status != 200 || sid.empty()) throw std::runtime_error("the player refused a subscription");
        subscription.sid = sid;
        subscription.renewAt = renewalTime(reply.headers);
    }

    // Halfway through what the player granted, which may be less than what was asked. A grant without end, as
    // Second-infinite, is taken for what was asked.
    Clock::time_point renewalTime(const std::string& head) const {
        const auto timeout = http::headerValue(head, "TIMEOUT");
        int seconds = options.subscribeSeconds;
        if (timeout.starts_with("Second-")) {
            const auto digits = std::string_view(timeout).substr(7);
            uint64_t granted = 0;
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), granted);
            if (error == std::errc() && end != digits.data())
                seconds = int(std::clamp<uint64_t>(granted, 2, uint64_t(options.subscribeSeconds)));
        }
        return Clock::now() + std::chrono::seconds(seconds) / 2;
    }

    void renew(Subscription& subscription) const {
        const auto reply =
            http::send("SUBSCRIBE", subscription.eventUrl,
                       "SID: " + subscription.sid + "\r\nTIMEOUT: Second-" + std::to_string(options.subscribeSeconds), "",
                       options.requestTimeoutMs, upnp::kMaxMessageBytes);
        if (reply.status == 200) {
            subscription.renewAt = renewalTime(reply.headers);
            return;
        }
        // The player forgot the subscription, as after a restart.
        subscribe(subscription);
    }

    bool fromPlayer(platform::Ipv4 peer) const {
        return std::ranges::find(playerHosts, platform::textOf(peer)) != playerHosts.end();
    }

    void listen() {
        for (;;) {
            platform::Endpoint peer;
            const platform::Socket client = platform::acceptFrom(listener, &peer);
            if (client == platform::kNoSocket) {
                if (stoppingListener) return;
                std::this_thread::sleep_for(kAcceptAgain); // that connection failed, not the listener
                continue;
            }
            // Another host on the network may have seen the SID; only the player's own address is believed.
            if (!fromPlayer(peer.address)) {
                platform::closeSocket(client);
                continue;
            }
            const auto deadline = Clock::now() + kNotifyLimit;
            std::string request;
            char buffer[4096];
            size_t headEnd = std::string::npos;
            size_t total = 0;
            bool chunked = false;
            std::optional<std::string> body;
            while (request.size() < upnp::kMaxMessageBytes) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
                if (left.count() <= 0) break;
                platform::setReceiveTimeout(client, std::min(left, std::chrono::milliseconds(kNotifyTimeoutMs)));
                const int read = platform::receiveSome(client, buffer, sizeof(buffer));
                if (read <= 0) break;
                request.append(buffer, size_t(read));
                if (headEnd == std::string::npos) {
                    headEnd = request.find("\r\n\r\n");
                    if (headEnd == std::string::npos) continue;
                    const auto head = request.substr(0, headEnd);
                    chunked = sameTextIgnoringAsciiCase(http::headerValue(head, "TRANSFER-ENCODING"), "chunked");
                    total = headEnd + 4 + size_t(number(http::headerValue(head, "CONTENT-LENGTH")));
                }
                if (chunked) {
                    body = dechunked(std::string_view(request).substr(headEnd + 4));
                    if (body) break;
                } else if (request.size() >= total) {
                    break;
                }
            }
            if (headEnd != std::string::npos && !chunked) body = request.substr(headEnd + 4);
            bool accepted = false;
            if (body && request.starts_with("NOTIFY ")) {
                const auto head = request.substr(0, headEnd);
                std::scoped_lock lock(mutex);
                received.push_back({http::headerValue(head, "SID"), std::move(*body)});
                accepted = true;
            }
            const std::string reply = accepted
                                          ? "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                                          : "HTTP/1.1 412 Precondition Failed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            platform::sendSome(client, reply);
            platform::endSending(client);
            platform::closeSocket(client);
        }
    }
};

PlayerEvents::PlayerEvents(const upnp::PlayerDescription& player, const std::vector<std::string>& kinds, LinkOptions options)
    : impl_(std::make_unique<Impl>(player, kinds, options)) {}

PlayerEvents::~PlayerEvents() = default;

std::deque<PlayerEvents::Notification> PlayerEvents::take() {
    std::deque<Impl::Received> received;
    {
        std::scoped_lock lock(impl_->mutex);
        received.swap(impl_->received);
    }
    std::deque<Notification> notifications;
    for (auto& item : received) {
        const auto subscribed = std::ranges::find(impl_->subscriptions, item.sid, &Impl::Subscription::sid);
        if (subscribed != impl_->subscriptions.end()) notifications.push_back({subscribed->kind, std::move(item.body)});
    }
    return notifications;
}

void PlayerEvents::renewDue() {
    for (auto& subscription : impl_->subscriptions) {
        if (Clock::now() < subscription.renewAt) continue;
        try {
            impl_->renew(subscription);
        } catch (...) {
            subscription.renewAt = Clock::now() + kRenewRetry;
            throw;
        }
    }
}

} // namespace camel::server
