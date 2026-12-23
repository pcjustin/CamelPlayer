// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Integration/CoverTunnel.h"

#include <algorithm>
#include <fstream>
#include <regex>
#include <stdexcept>

#include "Common/platform/Paths.h"
#include "Common/platform/RandomBytes.h"
#include "Common/util/Log.h"
#include "Server/Support/Http.h"
#include "Server/Support/Updates.h"

namespace camel::server {

namespace {

using Clock = std::chrono::steady_clock;

// A failed download, or a tunnel without an address, is tried again this much later, or at once when the setting changes.
constexpr auto kDownloadRetry = std::chrono::minutes(1);

std::string randomKey() {
    uint8_t bytes[16]{};
    platform::fillWithRandomBytes(bytes, sizeof(bytes));
    static constexpr char kHex[] = "0123456789abcdef";
    std::string key;
    for (const auto byte : bytes) {
        key += kHex[byte >> 4];
        key += kHex[byte & 15];
    }
    return key;
}

// `file` out of the .tgz `archive`, into the archive's folder.
void unpack(const std::filesystem::path& archive, const std::string& file) {
    const auto finished = platform::runForItsOutput("/usr/bin/tar -xzf \"" + utf8Of(archive) + "\" -C \"" +
                                                    utf8Of(archive.parent_path()) + "\" " + file);
    if (!finished || finished->exitCode != 0) throw std::runtime_error("the archive cannot be unpacked");
}

void sendAll(platform::Socket socket, std::string_view data) {
    while (!data.empty()) {
        const int sent = platform::sendSome(socket, data);
        if (sent <= 0) return;
        data.remove_prefix(size_t(sent));
    }
}

} // namespace

std::optional<std::string> quickTunnelUrl(std::string_view line) {
    static const std::regex pattern(R"(https://[a-z0-9-]+\.trycloudflare\.com)");
    std::match_results<std::string_view::const_iterator> match;
    if (!std::regex_search(line.begin(), line.end(), match, pattern) || match.str() == "https://api.trycloudflare.com")
        return std::nullopt;
    return match.str();
}

CoverTunnel::CoverTunnel(Options options) : options_(std::move(options)) {
    if (!options_.command)
        options_.command = [](const std::filesystem::path& executable, uint16_t port) {
            return "\"" + utf8Of(executable) + "\" tunnel --no-autoupdate --url http://127.0.0.1:" + std::to_string(port);
        };
    if (!options_.answers)
        options_.answers = [](const std::string& address, const std::stop_token& stop) {
            CancellationToken cancel;
            const std::stop_callback onStop(stop, [&] { cancel.cancel(); });
            try {
                return http::get(address, "*/*", cancel, size_t{1} << 20).status < 500; // serveHttp's 404
            } catch (const std::exception&) {
                return false;
            }
        };
    const platform::Socket listener = platform::openTcp();
    if (listener != platform::kNoSocket && !platform::bindTo(listener, {.address = platform::kLoopbackAddress}) &&
        platform::listenAt(listener, 8)) {
        port_ = platform::boundTo(listener).value_or(platform::Endpoint{}).port;
        listener_ = listener;
    } else if (listener != platform::kNoSocket) {
        platform::closeSocket(listener);
    }
    server_ = std::jthread([this](const std::stop_token& stop) { serveHttp(stop); });
    worker_ = std::jthread([this](const std::stop_token& stop) { run(stop); });
}

CoverTunnel::~CoverTunnel() {
    worker_ = {};
    halt();
    server_ = {};
    if (listener_ != platform::kNoSocket) platform::closeSocket(listener_);
}

void CoverTunnel::setEnabled(bool enabled) {
    std::lock_guard lock(mutex_);
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    startAt_ = Clock::now();
    if (!enabled) status_ = {};
    ++version_;
    changed_.notify_all();
}

void CoverTunnel::setPlaying(bool playing) {
    std::lock_guard lock(mutex_);
    if (playing_ == playing) return;
    playing_ = playing;
    if (!playing) idleSince_ = Clock::now();
    ++version_;
    changed_.notify_all();
}

void CoverTunnel::serve(std::vector<uint8_t> jpeg) {
    std::lock_guard lock(mutex_);
    cover_ = std::move(jpeg);
    key_ = cover_.empty() ? std::string() : randomKey();
}

std::string CoverTunnel::url() const {
    std::lock_guard lock(mutex_);
    if (status_.state != State::Ready || key_.empty()) return {};
    return tunnel_ + "/" + key_ + ".jpg";
}

CoverTunnel::Status CoverTunnel::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void CoverTunnel::run(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        const auto seen = version_;
        const auto changedSince = [&] { return version_ != seen; };
        const auto now = Clock::now();
        const bool wanted = enabled_ && (playing_ || now - idleSince_ < options_.idle);
        if (!wanted) {
            if (process_) {
                lock.unlock();
                halt();
                lock.lock();
                log::info("Cover tunnel: stopped");
            }
            if (status_.state != State::Failed) status_.state = State::Off;
            if (enabled_ && !playing_ && now - idleSince_ < options_.idle)
                changed_.wait_until(lock, stop, idleSince_ + options_.idle, changedSince);
            else
                changed_.wait(lock, stop, changedSince);
            continue;
        }
        if (!process_) {
            if (now < startAt_) {
                changed_.wait_until(lock, stop, startAt_, changedSince);
                continue;
            }
            if (!verified_) {
                lock.unlock();
                const bool ready = prepare(stop);
                lock.lock();
                if (!ready) {
                    startAt_ = Clock::now() + kDownloadRetry;
                    continue;
                }
                verified_ = true;
            }
            lock.unlock();
            const bool started = start();
            lock.lock();
            if (!started) startAt_ = Clock::now() + options_.restart;
            continue;
        }
        if (process_->ended()) {
            const bool named = !tunnel_.empty();
            lock.unlock();
            halt();
            if (!named) fail("cloudflared ended without an address");
            lock.lock();
            if (!named) {
                startAt_ = Clock::now() + kDownloadRetry;
                continue;
            }
            log::warn("Cover tunnel: cloudflared ended, starting it again");
            status_.state = State::Starting;
            startAt_ = Clock::now() + options_.restart;
            continue;
        }
        auto wake = now + std::chrono::seconds(1);
        if (!playing_ && idleSince_ + options_.idle < wake) wake = idleSince_ + options_.idle;
        if (status_.state == State::Starting && !tunnel_.empty()) {
            if (now >= readyAt_) {
                status_.state = State::Ready;
                fetched_ = false;
                offerAgainAt_ = now + options_.offerAgain;
                log::info("Cover tunnel: ready");
            } else {
                wake = std::min(wake, readyAt_);
            }
        } else if (offerAgainAt_ && now >= *offerAgainAt_) {
            offerAgainAt_.reset();
            bool alive = fetched_;
            if (!alive) {
                const auto address = tunnel_;
                lock.unlock();
                alive = options_.answers(address, stop);
                lock.lock();
            }
            if (alive) {
                unanswered_ = 0;
                if (!fetched_ && !key_.empty()) key_ = randomKey();
                continue;
            }
            status_.state = State::Starting;
            startAt_ = Clock::now() + options_.restart * (1 << std::min(unanswered_++, 10));
            lock.unlock();
            halt();
            log::warn("Cover tunnel: its address does not answer, starting another");
            lock.lock();
            continue;
        }
        changed_.wait_until(lock, stop, wake, changedSince);
    }
}

// cloudflared at its pinned release: kept when its SHA-256 matches, downloaded and checked otherwise.
bool CoverTunnel::prepare(const std::stop_token& stop) {
    std::error_code ec;
    const auto& executable = options_.executable;
    try {
        if (std::filesystem::exists(executable, ec) && update::sha256File(executable) == options_.sha256) return true;
    } catch (const std::exception&) {
    }
    {
        std::lock_guard lock(mutex_);
        status_ = {State::Downloading, {}};
    }
    log::info("Cover tunnel: downloading cloudflared");
    const auto partial = std::filesystem::path(executable).concat(L".download");
    try {
        std::filesystem::create_directories(executable.parent_path());
        CancellationToken cancel;
        const std::stop_callback onStop(stop, [&] { cancel.cancel(); });
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            if (!out) throw std::runtime_error("cannot write " + partial.filename().string());
            http::get(
                options_.downloadUrl, "application/octet-stream", cancel,
                [](unsigned status, uint64_t) {
                    if (status != 200) throw std::runtime_error("HTTP " + std::to_string(status));
                },
                [&](const char* data, size_t size) { out.write(data, std::streamsize(size)); });
            if (!out) throw std::runtime_error("cannot write " + partial.filename().string());
        }
        const auto check = [](const std::filesystem::path& file, const std::string& sha256) {
            if (update::sha256File(file) != sha256) throw std::runtime_error("the SHA-256 does not match");
        };
        if (options_.archiveSha256.empty()) {
            check(partial, options_.sha256);
            std::filesystem::rename(partial, executable);
        } else {
            check(partial, options_.archiveSha256);
            unpack(partial, executable.filename().string());
            std::filesystem::remove(partial, ec);
            check(executable, options_.sha256);
        }
        return true;
    } catch (const std::exception& e) {
        std::filesystem::remove(partial, ec);
        fail(std::string("cloudflared download: ") + e.what());
        return false;
    }
}

bool CoverTunnel::start() {
    auto started = platform::HelperProcess::start(options_.command(options_.executable, port_));
    if (!started.hasOutputPipe) {
        fail("cloudflared: no output pipe");
        return false;
    }
    if (!started.process) {
        fail("cloudflared did not start (error " + std::to_string(started.error) + ")");
        return false;
    }
    auto& process = *started.process;
    {
        std::lock_guard lock(mutex_);
        process_ = std::move(started.process);
        tunnel_.clear();
        status_ = {State::Starting, {}};
    }
    log::info("Cover tunnel: cloudflared started");
    reader_ = std::jthread([this, &process] {
        std::string pending;
        char buffer[4096];
        while (const size_t size = process.waitForOutput(buffer, sizeof(buffer))) {
            pending.append(buffer, size);
            for (size_t end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
                if (const auto url = quickTunnelUrl(std::string_view(pending).substr(0, end))) {
                    std::lock_guard lock(mutex_);
                    if (tunnel_.empty()) {
                        tunnel_ = *url;
                        readyAt_ = Clock::now() + options_.settle;
                        ++version_;
                        changed_.notify_all();
                    }
                }
                pending.erase(0, end + 1);
            }
        }
    });
    return true;
}

void CoverTunnel::halt() {
    std::unique_ptr<platform::HelperProcess> process;
    {
        std::lock_guard lock(mutex_);
        process = std::move(process_);
        tunnel_.clear();
    }
    if (process) process->end();
    // Its output pipe closed with the process, which ends the reader.
    reader_ = {};
}

void CoverTunnel::fail(std::string error) {
    log::warn("Cover tunnel: %s", error.c_str());
    std::lock_guard lock(mutex_);
    status_ = {State::Failed, std::move(error)};
}

// One request at a time is plenty: only Discord's image proxy asks, once per cover.
void CoverTunnel::serveHttp(const std::stop_token& stop) {
    if (listener_ == platform::kNoSocket) return;
    while (!stop.stop_requested()) {
        if (!platform::readableWithin(listener_, std::chrono::milliseconds(200))) continue;
        const platform::Socket client = platform::acceptFrom(listener_);
        if (client == platform::kNoSocket) continue;
        platform::setReceiveTimeout(client, std::chrono::seconds(5));
        std::string request;
        char buffer[2048];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 8192) {
            const int n = platform::receiveSome(client, buffer, sizeof(buffer));
            if (n <= 0) break;
            request.append(buffer, size_t(n));
        }
        std::string body;
        {
            std::lock_guard lock(mutex_);
            if (!key_.empty() && request.starts_with("GET /" + key_ + ".jpg ")) {
                body.assign(cover_.begin(), cover_.end());
                fetched_ = true;
            }
        }
        sendAll(client, body.empty() ? std::string("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                                     : "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                                           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        platform::endSending(client);
        platform::closeSocket(client);
    }
}

} // namespace camel::server
