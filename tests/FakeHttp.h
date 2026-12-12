// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// A minimal HTTP/1.1 server on 127.0.0.1 that stands in for the services the Server talks to.
#pragma once
#include <gtest/gtest.h>

#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Common/platform/Sockets.h"

namespace testutil {

class FakeHttp {
public:
    FakeHttp() {
        listener_ = camel::platform::openTcp();
        EXPECT_FALSE(camel::platform::bindTo(listener_, {camel::platform::kLoopbackAddress, 0}));
        port_ = camel::platform::boundTo(listener_).value_or(camel::platform::Endpoint{}).port;
        camel::platform::listenAt(listener_, 8);
        thread_ = std::thread([this] { serve(); });
    }
    ~FakeHttp() {
        camel::platform::closeSocket(listener_);
        thread_.join();
    }
    FakeHttp(const FakeHttp&) = delete;
    FakeHttp& operator=(const FakeHttp&) = delete;

    std::string base() const { return "http://127.0.0.1:" + std::to_string(port_); }
    // Answers a request whose target (path and query) is `target`, or, failing an exact route, starts with it; the
    // longest such route wins.
    void route(const std::string& target, std::string body, int status = 200) {
        std::lock_guard lock(mutex_);
        routes_[target] = {status, std::move(body)};
    }
    // Every request's head so far, oldest first.
    std::vector<std::string> requests() const {
        std::lock_guard lock(mutex_);
        return requests_;
    }

private:
    void serve() {
        for (;;) {
            const camel::platform::Socket client = camel::platform::acceptFrom(listener_);
            if (client == camel::platform::kNoSocket) return;
            std::string request;
            char buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                const int read = camel::platform::receiveSome(client, buffer, sizeof(buffer));
                if (read <= 0) break;
                request.append(buffer, size_t(read));
            }
            const auto start = request.find(' ') + 1;
            const std::string target = request.substr(start, request.find(' ', start) - start);
            std::pair<int, std::string> response{404, "{}"};
            {
                std::lock_guard lock(mutex_);
                requests_.push_back(request.substr(0, request.find("\r\n\r\n")));
                if (const auto exact = routes_.find(target); exact != routes_.end()) {
                    response = exact->second;
                } else {
                    size_t longest = 0;
                    for (const auto& [prefix, answer] : routes_)
                        if (target.starts_with(prefix) && prefix.size() > longest) {
                            longest = prefix.size();
                            response = answer;
                        }
                }
            }
            const std::string head = "HTTP/1.1 " + std::to_string(response.first) + (response.first == 200 ? " OK" : " Error") +
                                     "\r\nContent-Length: " + std::to_string(response.second.size()) +
                                     "\r\nConnection: close\r\n\r\n";
            const std::string whole = head + response.second;
            for (size_t sent = 0; sent < whole.size();) {
                const int n = camel::platform::sendSome(client, std::string_view(whole).substr(sent, 1 << 16));
                if (n <= 0) break;
                sent += size_t(n);
            }
            camel::platform::endSending(client);
            camel::platform::closeSocket(client);
        }
    }

    camel::platform::SocketsInUse sockets_;
    camel::platform::Socket listener_ = camel::platform::kNoSocket;
    uint16_t port_ = 0;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::map<std::string, std::pair<int, std::string>> routes_;
    std::vector<std::string> requests_;
};

} // namespace testutil
