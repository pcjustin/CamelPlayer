// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "Server/Api/ServerApi.h"
#include "Server/Artwork/ArtworkProvider.h"

namespace camel::server {

struct Listen {
    std::string title, artist, album;
    int64_t startedMs = 0;
    int64_t durationMs = 0;
};

std::string listenBrainzAddress();

struct ListenBrainzOptions {
    std::string address = listenBrainzAddress();
    std::chrono::milliseconds betweenRequests = std::chrono::seconds(1);
    std::chrono::milliseconds beforeRetry = std::chrono::minutes(5);
};

class ListenBrainz {
public:
    explicit ListenBrainz(std::filesystem::path file = {}, ListenBrainzOptions options = {});
    ~ListenBrainz();
    ListenBrainz(const ListenBrainz&) = delete;
    ListenBrainz& operator=(const ListenBrainz&) = delete;

    void configure(bool enabled);
    ListenBrainzStatus connect(const std::string& token);
    void started(const Listen& listen);
    void heard(const Listen& listen);
    ListenBrainzStatus status() const;
    void cancel();

private:
    enum class Answer : uint8_t { Taken, TokenRefused, ListenRefused, NotNow };

    void load();
    void save(const std::string& text) const;
    std::string kept() const;
    ListenBrainzStatus told() const;
    bool recording() const;
    bool sending() const;
    bool retryDue() const;
    Answer submit(const std::string& token, const char* type, const std::vector<Listen>& listens) const;
    void sendNext(std::unique_lock<std::mutex>& lock);
    void settle(Answer answer, size_t sent);
    void work(const std::stop_token& stop);

    std::filesystem::path file_;
    bool leftAsItIs_ = false;
    ListenBrainzOptions options_;
    CancellationToken cancel_;
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    bool enabled_ = false;
    bool changed_ = false;
    std::string token_, user_;
    std::optional<Listen> playing_;
    std::vector<Listen> waiting_;
    size_t batch_;
    std::chrono::steady_clock::time_point retryAt_;
    ListenBrainzProblem problem_ = ListenBrainzProblem::None;
    std::jthread worker_;
};

} // namespace camel::server
