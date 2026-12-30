// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Integration/ListenBrainz.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

#include "Common/Version.h"
#include "Common/platform/Environment.h"
#include "Common/platform/Secrets.h"
#include "Common/util/HeldFiles.h"
#include "Common/util/Log.h"
#include "Server/Support/Http.h"

namespace camel::server {

namespace {

using nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr size_t kListensPerRequest = 100;
constexpr size_t kMaxReplyBytes = size_t{64} * 1024;
constexpr int64_t kShortestMs = 30'000;

bool canBeSent(const Listen& listen) {
    return !listen.title.empty() && !listen.artist.empty() && (!listen.durationMs || listen.durationMs >= kShortestMs);
}

json payloadOf(const Listen& listen, bool timed) {
    json about{{"media_player", "CamelPlayer"},
               {"submission_client", "CamelPlayer"},
               {"submission_client_version", CAMEL_VERSION_STRING}};
    if (listen.durationMs) about["duration_ms"] = listen.durationMs;
    json track{{"artist_name", listen.artist}, {"track_name", listen.title}, {"additional_info", std::move(about)}};
    if (!listen.album.empty()) track["release_name"] = listen.album;
    json payload{{"track_metadata", std::move(track)}};
    if (timed) payload["listened_at"] = listen.startedMs / 1000;
    return payload;
}

std::string textOf(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool looksLikeAToken(const std::string& token) {
    return std::ranges::all_of(token, [](char c) { return c > ' ' && c <= '~'; });
}

} // namespace

std::string listenBrainzAddress() {
    if (auto named = platform::environmentText("CAMELPLAYER_LISTENBRAINZ_URL"); named && named->starts_with("http://127.0.0.1:"))
        return *named;
    return "https://api.listenbrainz.org";
}

ListenBrainz::ListenBrainz(std::filesystem::path file, ListenBrainzOptions options)
    : file_(std::move(file)), options_(std::move(options)), batch_(kListensPerRequest) {
    load();
    worker_ = std::jthread([this](const std::stop_token& stop) { work(stop); });
}

ListenBrainz::~ListenBrainz() {
    cancel();
}

void ListenBrainz::cancel() {
    cancel_.cancel();
}

void ListenBrainz::load() {
    std::error_code error;
    if (file_.empty() || (!std::filesystem::exists(file_, error) && !error)) return;
    std::ifstream in(file_, std::ios::binary);
    if (!in) {
        log::warn("ListenBrainz: its file cannot be opened and is left as it is");
        leftAsItIs_ = true;
        return;
    }
    try {
        const std::string sealed{std::istreambuf_iterator<char>(in), {}};
        const auto j = json::parse(platform::openedForThisUser(sealed));
        std::vector<Listen> waiting;
        for (const auto& listen : j.at("waiting"))
            waiting.push_back({listen.at("title").get<std::string>(), listen.at("artist").get<std::string>(),
                               listen.at("album").get<std::string>(), listen.at("startedMs").get<int64_t>(),
                               listen.at("durationMs").get<int64_t>()});
        token_ = j.at("token").get<std::string>();
        user_ = j.at("user").get<std::string>();
        waiting_ = std::move(waiting);
    } catch (const std::exception& e) {
        log::warn("ListenBrainz: its file could not be read and is kept with .bad added to its name: %s", e.what());
        token_.clear();
        in.close();
        std::filesystem::rename(file_, std::filesystem::path(file_).concat(L".bad"), error);
        leftAsItIs_ = bool(error);
    }
}

std::string ListenBrainz::kept() const {
    json waiting = json::array();
    for (const auto& listen : waiting_)
        waiting.push_back({{"title", listen.title},
                           {"artist", listen.artist},
                           {"album", listen.album},
                           {"startedMs", listen.startedMs},
                           {"durationMs", listen.durationMs}});
    return textOf({{"token", token_}, {"user", user_}, {"waiting", std::move(waiting)}});
}

void ListenBrainz::save(const std::string& text) const {
    if (file_.empty() || leftAsItIs_) return;
    try {
        const auto sealed = platform::sealedForThisUser(text, "CamelPlayer ListenBrainz");
        const auto written = std::filesystem::path(file_).concat(L".new");
        {
            std::ofstream out(written, std::ios::binary | std::ios::trunc);
            out.write(sealed.data(), std::streamsize(sealed.size()));
            out.close();
            if (!out) throw std::runtime_error("not written");
        }
        if (!replacedOnceNotHeld(written, file_)) throw std::runtime_error("not replaced");
    } catch (const std::exception& e) {
        log::warn("ListenBrainz: its file could not be saved: %s", e.what());
    }
}

bool ListenBrainz::recording() const {
    return enabled_ && !token_.empty();
}

bool ListenBrainz::sending() const {
    return recording() && problem_ != ListenBrainzProblem::TokenRefused;
}

bool ListenBrainz::retryDue() const {
    return Clock::now() >= retryAt_;
}

void ListenBrainz::configure(bool enabled) {
    const std::lock_guard lock(mutex_);
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    playing_.reset();
    retryAt_ = {};
    wake_.notify_all();
}

ListenBrainzStatus ListenBrainz::told() const {
    if (token_.empty()) return {};
    return {user_, int64_t(waiting_.size()), problem_};
}

ListenBrainzStatus ListenBrainz::status() const {
    const std::lock_guard lock(mutex_);
    return told();
}

ListenBrainzStatus ListenBrainz::connect(const std::string& token) {
    const auto failed = [this](ListenBrainzProblem problem) {
        auto now = status();
        now.problem = problem;
        return now;
    };
    std::string user;
    if (!token.empty()) {
        if (!looksLikeAToken(token)) return failed(ListenBrainzProblem::TokenRefused);
        try {
            const auto reply =
                http::ask(options_.address + "/1/validate-token", "Authorization: Token " + token, {}, cancel_, kMaxReplyBytes);
            if (reply.status == 401) return failed(ListenBrainzProblem::TokenRefused);
            if (reply.status != 200) return failed(ListenBrainzProblem::Unreachable);
            const auto j = json::parse(reply.body);
            if (!j.at("valid").get<bool>()) return failed(ListenBrainzProblem::TokenRefused);
            user = j.at("user_name").get<std::string>();
        } catch (const std::exception& e) {
            log::warn("ListenBrainz: the token could not be checked: %s", e.what());
            return failed(ListenBrainzProblem::Unreachable);
        }
    }
    const std::lock_guard lock(mutex_);
    if (!token.empty() && user != user_) {
        waiting_.clear();
        user_ = user;
    }
    token_ = token;
    playing_.reset();
    problem_ = ListenBrainzProblem::None;
    retryAt_ = {};
    changed_ = true;
    wake_.notify_all();
    return told();
}

void ListenBrainz::started(const Listen& listen) {
    const std::lock_guard lock(mutex_);
    if (!recording() || !canBeSent(listen)) return;
    playing_ = listen;
    wake_.notify_all();
}

void ListenBrainz::heard(const Listen& listen) {
    const std::lock_guard lock(mutex_);
    if (!recording() || !canBeSent(listen)) return;
    waiting_.push_back(listen);
    changed_ = true;
    wake_.notify_all();
}

ListenBrainz::Answer ListenBrainz::submit(const std::string& token, const char* type, const std::vector<Listen>& listens) const {
    json payload = json::array();
    const bool timed = std::string_view(type) != "playing_now";
    for (const auto& listen : listens) payload.push_back(payloadOf(listen, timed));
    try {
        const auto reply = http::ask(options_.address + "/1/submit-listens",
                                     "Authorization: Token " + token + "\r\nContent-Type: application/json",
                                     textOf({{"listen_type", type}, {"payload", std::move(payload)}}), cancel_, kMaxReplyBytes);
        if (reply.status == 200) return Answer::Taken;
        log::warn("ListenBrainz answered %u", reply.status);
        if (reply.status == 401) return Answer::TokenRefused;
        if (reply.status == 400) return Answer::ListenRefused;
    } catch (const std::exception& e) {
        log::warn("ListenBrainz: %s", e.what());
    }
    return Answer::NotNow;
}

void ListenBrainz::settle(Answer answer, size_t sent) {
    switch (answer) {
    case Answer::TokenRefused:
        problem_ = ListenBrainzProblem::TokenRefused;
        return;
    case Answer::NotNow:
        problem_ = ListenBrainzProblem::Unreachable;
        retryAt_ = Clock::now() + options_.beforeRetry;
        return;
    case Answer::ListenRefused:
        if (sent > 1) {
            batch_ = 1;
            return;
        }
        log::warn("ListenBrainz refused a listen, which is left out");
        batch_ = kListensPerRequest;
        break;
    case Answer::Taken:
        problem_ = ListenBrainzProblem::None;
        break;
    }
    waiting_.erase(waiting_.begin(), waiting_.begin() + std::ptrdiff_t(std::min(sent, waiting_.size())));
    changed_ = true;
}

void ListenBrainz::sendNext(std::unique_lock<std::mutex>& lock) {
    const std::string token = token_;
    if (const auto playing = std::exchange(playing_, std::nullopt)) {
        lock.unlock();
        const auto answer = submit(token, "playing_now", {*playing});
        lock.lock();
        if (token == token_ && answer == Answer::TokenRefused) settle(answer, 0);
        return;
    }
    const std::vector<Listen> listens(waiting_.begin(), waiting_.begin() + std::ptrdiff_t(std::min(batch_, waiting_.size())));
    lock.unlock();
    const auto answer = submit(token, listens.size() == 1 ? "single" : "import", listens);
    lock.lock();
    if (token == token_) settle(answer, listens.size());
}

void ListenBrainz::work(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        const auto due = [this] { return changed_ || (sending() && (playing_ || (!waiting_.empty() && retryDue()))); };
        if (sending() && !waiting_.empty())
            wake_.wait_until(lock, stop, retryAt_, due);
        else
            wake_.wait(lock, stop, due);
        if (std::exchange(changed_, false)) {
            const std::string text = kept();
            lock.unlock();
            save(text);
            lock.lock();
        } else if (!stop.stop_requested() && due()) {
            sendNext(lock);
            wake_.wait_for(lock, stop, options_.betweenRequests, [] { return false; });
        }
    }
    if (changed_) save(kept());
}

} // namespace camel::server
