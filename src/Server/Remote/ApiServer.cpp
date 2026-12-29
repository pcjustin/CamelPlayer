// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Server/Remote/ApiServer.h"

#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "Common/platform/Sockets.h"
#include "Common/util/Log.h"
#include "Common/util/ReadWholeFile.h"
#include "Common/platform/Paths.h"
#include "Common/util/ScopeExit.h"
#include "Server/Api/ApiCalls.h"
#include "Server/Api/ApiTypesJson.h"
#include "Server/Api/Caller.h"
#include "Server/Remote/ApiSession.h"
#include "Server/Remote/Connection.h"
#include "Server/Remote/Pairings.h"

namespace camel::server {

using nlohmann::json;
using namespace remote;

namespace {

constexpr size_t kMaxHead = size_t{16} * 1024;
constexpr size_t kMaxMessage = size_t{4} * 1024 * 1024;
constexpr size_t kMaxUpload = size_t{64} * 1024 * 1024;
constexpr auto kHeadTimeout = std::chrono::seconds(10);
constexpr auto kBodyTimeout = std::chrono::seconds(60);
constexpr size_t kMostWaiting = 64, kMostWaitingFromOne = 16;
constexpr size_t kMostChallenges = 64;
constexpr int64_t kChallengeLifetimeMs = 60000;

void respond(platform::Socket s, int status, const char* reason, const std::string& type, const std::string& body,
             const std::string& extra = {}) {
    sendAll(s, "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\nContent-Type: " + type +
                   "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + extra + "Connection: close\r\n\r\n" + body);
}

void respondError(platform::Socket s, int status, const char* reason, const std::exception_ptr& error) {
    respond(s, status, reason, "application/json",
            json{{"error", api::errorOf(error)}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

void writeUpload(const std::filesystem::path& file, const std::string& body) {
    std::ofstream out(file, std::ios::binary);
    out.write(body.data(), std::streamsize(body.size()));
    out.close();
    if (out) return;
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
    throw std::runtime_error("the Server cannot keep the file");
}

std::string readFile(const std::filesystem::path& file) {
    return readWholeFile(file).value_or(std::string());
}

int64_t number(const std::map<std::string, std::string>& query, const char* key) {
    const auto found = query.find(key);
    if (found == query.end()) throw std::invalid_argument(std::string("API: no ") + key);
    size_t used = 0;
    const auto value = std::stoll(found->second, &used);
    if (used != found->second.size()) throw std::invalid_argument(std::string("API: ") + key + " is not a number");
    return value;
}

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// The token of `Authorization: Bearer <token>`.
std::string bearer(const websocket::HttpHead& request) {
    const auto value = request.header("authorization");
    return value.starts_with("Bearer ") ? value.substr(7) : std::string();
}

json errorBody(const char* code, const std::string& message) {
    return json{{"error", {{"code", code}, {"message", message}}}};
}

std::string textOf(const std::map<std::string, std::string>& query, const char* key) {
    const auto found = query.find(key);
    return found == query.end() ? std::string() : found->second;
}

} // namespace

struct ApiServer::Impl {
    struct Client {
        platform::Socket socket = platform::kNoSocket; // until its thread closes it
        std::shared_ptr<ApiSession> session;
        std::shared_ptr<Connection> connection;
        std::string device; // the paired device it belongs to
        std::thread thread;
        bool done = false;
        platform::Ipv4 address; // the peer's
        bool waiting = true;
    };

    Impl(LocalServer& s, Options o) : server(s), options(std::move(o)), pairings(options.pairings) {}

    LocalServer& server;
    Options options;
    Pairings pairings;
    platform::SocketsInUse sockets;
    platform::Socket listener = platform::kNoSocket;
    uint16_t port = 0;
    mutable std::mutex mutex;
    std::map<uint64_t, Client> clients;
    std::map<std::string, int64_t> challenges; // asked of computers introducing themselves, until when each is good
    struct Following {
        std::string zone;
        uint64_t serial = 0; // its connection's count, as calls are answered in no fixed order
    };
    std::map<uint64_t, Following> followed; // the zone each connection's Control point follows
    uint64_t lastClient = 0;
    bool stopping = false;
    std::atomic<size_t> sessions{0};
    uint64_t observer = 0;
    std::thread acceptor;

    void listen() {
        for (int i = 0; i < std::max(1, options.portsToTry); ++i) {
            const auto wanted = uint16_t(options.port == 0 ? 0 : options.port + i);
            const platform::Socket s = platform::openTcp();
            if (s == platform::kNoSocket) break;
            platform::claimPortAlone(s);
            const auto address = options.loopbackOnly ? platform::kLoopbackAddress : platform::kAnyAddress;
            if (!platform::bindTo(s, {address, wanted}) && platform::listenForMany(s)) {
                listener = s;
                port = platform::boundTo(s).value_or(platform::Endpoint{address, wanted}).port;
                return;
            }
            platform::closeSocket(s);
            if (options.port == 0) break;
        }
        throw std::runtime_error("Server API: no free port from " + std::to_string(options.port));
    }

    void accept() {
        for (;;) {
            platform::Endpoint peer;
            const platform::Socket s = platform::acceptFrom(listener, &peer);
            std::lock_guard lock(mutex);
            if (stopping) {
                if (s != platform::kNoSocket) platform::closeSocket(s);
                return;
            }
            if (s == platform::kNoSocket) continue;
            for (auto it = clients.begin(); it != clients.end();) {
                if (!it->second.done) {
                    ++it;
                    continue;
                }
                it->second.thread.join();
                it = clients.erase(it);
            }
            // Connections that have not said what they want yet each hold a thread for up to kHeadTimeout: only a few
            // at a time from one address, and not many from all.
            const platform::Ipv4 address = peer.address;
            size_t waiting = 0, fromAddress = 0;
            for (const auto& [other, c] : clients)
                if (!c.done && c.waiting) {
                    ++waiting;
                    fromAddress += c.address == address;
                }
            if (waiting >= kMostWaiting || fromAddress >= kMostWaitingFromOne) {
                platform::closeSocket(s);
                continue;
            }
            const auto id = ++lastClient;
            auto& client = clients[id];
            client.socket = s;
            client.address = address;
            try {
                client.thread = std::thread([this, id, s] { serve(id, s); });
            } catch (const std::system_error& e) {
                log::warn("Server API: a connection refused: %s", e.what());
                clients.erase(id);
                platform::closeSocket(s);
            }
        }
    }

    // The client's socket is closed only after it is marked done, so the destructor never shuts another's.
    void finished(uint64_t id) {
        std::lock_guard lock(mutex);
        clients[id].done = true;
        clients[id].socket = platform::kNoSocket;
        clients[id].session.reset();
    }

    void heard(uint64_t id) {
        std::lock_guard lock(mutex);
        clients[id].waiting = false;
    }

    void serve(uint64_t id, platform::Socket s) {
        std::string rest;
        try {
            const auto head = readHead(s, rest, kMaxHead, kHeadTimeout);
            if (head) {
                const auto request = websocket::parseHead(*head);
                const std::string path = request.second.substr(0, request.second.find('?'));
                // Only pairing goes without a paired device's token.
                if (path == "/pair" && request.first == "POST") {
                    servePair(id, s, request, rest);
                } else if (const auto device = pairings.deviceOf(bearer(request)); !device) {
                    respondNotPaired(s);
                } else if (heard(id); path == "/api" && request.first == "GET") {
                    serveApi(id, s, request, std::move(rest), device->id);
                    return;
                } else {
                    serveHttp(s, request, path, rest);
                }
            }
        } catch (const std::invalid_argument&) {
            respondError(s, 400, "Bad Request", std::current_exception());
        } catch (const std::out_of_range&) {
            respondError(s, 400, "Bad Request", std::current_exception());
        } catch (const json::exception&) {
            respondError(s, 400, "Bad Request", std::current_exception());
        } catch (const std::exception& e) {
            log::warn("Server API: %s", e.what());
        }
        finished(id);
        platform::closeSocket(s);
    }

    json versionsServedTo(const websocket::HttpHead& request) const {
        if (request.header(kKnowsBackends).empty()) return {{"min", options.apiMax + 1}, {"max", options.apiMax + 1}};
        return {{"min", options.apiMin}, {"max", options.apiMax}};
    }

    void servePair(uint64_t id, platform::Socket s, const websocket::HttpHead& request, std::string& rest) {
        if (!request.header("origin").empty()) {
            respond(s, 403, "Forbidden", "application/json", errorBody("refused", "pairing refused: asked by a web page").dump());
            return;
        }
        const auto lengthText = request.header("content-length");
        const size_t length = lengthText.empty() ? 0 : size_t(std::stoull(lengthText));
        if (length > kMaxHead) throw std::invalid_argument("API: a pairing request too long");
        const auto body = readBody(s, rest, length, kHeadTimeout);
        if (!body) return;
        heard(id);
        const auto asked = json::parse(*body);
        const auto text = [&](const char* key) {
            return asked.contains(key) && asked[key].is_string() ? asked[key].get<std::string>() : std::string();
        };
        const auto versions = versionsServedTo(request);
        const auto spoken = asked.value("api", options.apiMax);
        if (spoken < versions.at("min").get<uint32_t>() || spoken > versions.at("max").get<uint32_t>()) {
            auto refusal = errorBody("versionMismatch", "pairing refused: no version in common");
            refusal["error"]["api"] = versions;
            refusal["error"]["version"] = options.appVersion;
            respond(s, 426, "Upgrade Required", "application/json", refusal.dump());
            return;
        }
        const auto computer = text("server");
        const auto challenge = text("challenge");
        const auto proof = text("proof");
        const bool trusted = !computer.empty() && !proof.empty() && options.trusts && takeChallenge(challenge) &&
                             options.trusts(computer, challenge, proof);
        const auto answer = pairings.pair(asked.at("name").get<std::string>(), text("code"), nowMs(), computer, trusted);
        // Told outside the lock the Server's events take: a Control point that stopped reading holds up this send alone.
        if (answer.stoppedNow) {
            std::vector<std::shared_ptr<ApiSession>> told;
            {
                std::lock_guard lock(mutex);
                for (auto& [client, c] : clients)
                    if (c.session) told.push_back(c.session);
            }
            for (const auto& session : told) session->notify({{"kind", "pairingStopped"}, {"until", answer.stoppedUntil}});
        }
        if (!answer.token.empty()) {
            respond(s, 200, "OK", "application/json", json{{"token", answer.token}, {"device", answer.device}}.dump());
            return;
        }
        auto error = errorBody(answer.error.c_str(), "pairing refused: " + answer.error);
        if (!answer.suggestion.empty()) error["error"]["suggestion"] = answer.suggestion;
        if (answer.error == "codeNeeded" && !computer.empty() && options.trusts && options.knows && options.knows(computer))
            if (auto fresh = newChallenge(); !fresh.empty()) error["error"]["challenge"] = std::move(fresh);
        if (answer.stoppedUntil) error["error"]["until"] = answer.stoppedUntil;
        const bool stopped = answer.error == "stopped" || answer.stoppedNow;
        const bool taken = answer.error == "nameTaken";
        respond(s,
                stopped ? 429
                : taken ? 409
                        : 403,
                stopped ? "Too Many Requests"
                : taken ? "Conflict"
                        : "Forbidden",
                "application/json", error.dump());
    }

    // A challenge for a computer introducing itself, good once for a minute; none while many are out, as one being
    // answered is never pushed out.
    std::string newChallenge() {
        std::lock_guard lock(mutex);
        const int64_t now = nowMs();
        std::erase_if(challenges, [&](const auto& c) { return c.second < now; });
        if (challenges.size() >= kMostChallenges) return {};
        auto challenge = Pairings::challenge();
        challenges[challenge] = now + kChallengeLifetimeMs;
        return challenge;
    }

    bool takeChallenge(const std::string& challenge) {
        std::lock_guard lock(mutex);
        const auto found = challenges.find(challenge);
        if (found == challenges.end()) return false;
        const bool fresh = found->second >= nowMs();
        challenges.erase(found);
        return fresh;
    }

    // The calls of pairing, which every paired device may make (docs/Plan.md 17.8).
    std::optional<ApiSession::Answer> pairingCall(const std::string& call, const json& args) {
        if (call == "pairingCode")
            return ApiSession::Answer{json{{"code", pairings.newCode(nowMs())}, {"validMs", Pairings::kCodeLifetimeMs}}, {}};
        if (call == "pairedDevices") return ApiSession::Answer{devicesJson(), {}};
        if (call == "revokeDevice") {
            const auto device = args.at(0).get<std::string>();
            return ApiSession::Answer{pairings.revoke(device), [this, device] { close(device); }};
        }
        if (call == "resetOwner") {
            pairings.resetOwner();
            return ApiSession::Answer{nullptr, [this] { close({}); }};
        }
        if (call == "codeRequired") return ApiSession::Answer{pairings.codeRequired(), {}};
        if (call == "requireCode") {
            pairings.requireCode(args.at(0).get<bool>());
            return ApiSession::Answer{nullptr, {}};
        }
        // The zone the calling Control point follows, which the paired devices list shows (docs/Plan.md §17.8).
        if (call == "follow") {
            const auto serial = args.size() > 1 ? args.at(1).get<uint64_t>() : 0;
            std::lock_guard lock(mutex);
            auto& following = followed[currentCaller().connection];
            if (serial >= following.serial) following = {args.at(0).get<std::string>(), serial};
            return ApiSession::Answer{nullptr, {}};
        }
        if (options.calls)
            if (auto answer = options.calls(call, args)) return answer;
        if (call == "renameDevice") {
            const auto device = currentCaller().device;
            const auto name = args.at(0).get<std::string>();
            const auto renamed = pairings.rename(device, name);
            if (renamed.error.empty()) {
                std::lock_guard lock(mutex);
                for (auto& [id, client] : clients)
                    if (client.session && client.device == device) client.session->setCallerName(name);
                return ApiSession::Answer{json{{"name", name}}, {}};
            }
            return ApiSession::Answer{json{{"error", renamed.error}, {"suggestion", renamed.suggestion}}, {}};
        }
        return std::nullopt;
    }

    std::string deviceName(const std::string& device) const {
        for (const auto& paired : pairings.devices())
            if (paired.id == device) return paired.name;
        return {};
    }

    json devicesJson() const {
        json out = json::array();
        std::lock_guard lock(mutex);
        for (const auto& device : pairings.devices()) {
            const bool connected =
                std::ranges::any_of(clients, [&](const auto& c) { return c.second.session && c.second.device == device.id; });
            std::string zone;
            for (const auto& [id, client] : clients)
                if (client.session && client.device == device.id)
                    if (const auto found = followed.find(id); found != followed.end()) zone = found->second.zone;
            out.push_back(
                {{"id", device.id}, {"name", device.name}, {"paired", device.paired}, {"connected", connected}, {"zone", zone}});
        }
        return out;
    }

    // Closes the connections of `device`, or of every device when empty.
    void close(const std::string& device) {
        std::lock_guard lock(mutex);
        for (auto& [id, client] : clients)
            if (client.connection && (device.empty() || client.device == device)) client.connection->shut(1008);
    }

    void serveApi(uint64_t id, platform::Socket s, const websocket::HttpHead& request, std::string rest,
                  const std::string& device) {
        const auto key = request.header("sec-websocket-key");
        if (key.empty() || request.header("sec-websocket-version") != "13") {
            respond(s, 426, "Upgrade Required", "text/plain", "a WebSocket is needed here", "Sec-WebSocket-Version: 13\r\n");
            finished(id);
            platform::closeSocket(s);
            return;
        }
        sendAll(s, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                       websocket::acceptKey(key) + "\r\n\r\n");
        auto connection = std::make_shared<Connection>(s, false, std::move(rest));
        auto session = std::make_shared<ApiSession>(
            server, [connection](const std::string& message) { connection->send(message); },
            json{{"api", versionsServedTo(request)},
                 {"server", {{"id", options.serverId}, {"name", options.serverName}, {"version", options.appVersion}}},
                 {"features", options.features},
                 {"device", device}},
            [this](const std::string& call, const json& args) { return pairingCall(call, args); },
            Caller{device, deviceName(device), id});
        {
            std::lock_guard lock(mutex);
            clients[id].session = session;
            clients[id].connection = connection;
            clients[id].device = device;
        }
        if (!pairings.deviceOf(bearer(request))) connection->shut(1008);
        ++sessions;
        try {
            while (const auto message = connection->read(kMaxMessage)) session->receive(*message);
        } catch (const std::invalid_argument& e) {
            log::warn("Server API: a connection closed for %s", e.what());
            connection->shut(1008);
        }
        --sessions;
        {
            std::lock_guard lock(mutex);
            clients[id].session.reset();
        }
        session.reset();
        {
            std::lock_guard lock(mutex);
            clients[id].connection.reset();
            clients[id].done = true;
            clients[id].socket = platform::kNoSocket;
            followed.erase(id);
        }
        connection.reset();
    }

    static void respondNotPaired(platform::Socket s) {
        respond(s, 401, "Unauthorized", "application/json",
                errorBody("notPaired", "this device is not paired with the Server").dump());
    }

    void serveHttp(platform::Socket s, const websocket::HttpHead& request, const std::string& path, std::string& rest) {
        try {
            const auto query = websocket::queryOf(request.second);
            const auto lengthText = request.header("content-length");
            const size_t length = lengthText.empty() ? 0 : size_t(std::stoull(lengthText));
            if (length > kMaxUpload) {
                respond(s, 413, "Content Too Large", "text/plain", "the upload is too large");
                return;
            }
            const auto body = readBody(s, rest, length, kBodyTimeout);
            if (!body) return;
            if (!pairings.deviceOf(bearer(request))) return respondNotPaired(s);
            const auto bytes = [&] { return std::vector<uint8_t>(body->begin(), body->end()); };
            if (request.first == "GET" && path == "/artwork") {
                ArtworkRequest r;
                from_json(json(textOf(query, "kind")), r.kind);
                r.id = query.contains("id") ? number(query, "id") : 0;
                r.path = textOf(query, "path");
                r.name = textOf(query, "name");
                if (query.contains("pixels")) r.pixels = unsigned(number(query, "pixels"));
                const auto found = server.artwork(r);
                const auto image = found ? readWholeFile(found->path) : std::nullopt;
                if (!image || image->empty()) {
                    respond(s, 404, "Not Found", "text/plain", "no artwork");
                    return;
                }
                respond(s, 200, "OK", "image/jpeg", *image, "X-Artwork-Key: " + found->key + "\r\n");
            } else if (request.first == "POST" && path == "/artist-picture") {
                respond(s, 200, "OK", "application/json", json(server.setArtistPicture(textOf(query, "name"), bytes())).dump());
            } else if (request.first == "POST" && path == "/playlist") {
                const auto imported = [&] {
                    const auto folder = uploadPath(L"playlist");
                    std::filesystem::create_directory(folder);
                    const auto removeUpload = ScopeExit([&] {
                        std::error_code ignored;
                        std::filesystem::remove_all(folder, ignored);
                    });
                    const auto name = pathFromUtf8(textOf(query, "name")).filename();
                    const auto file = folder / (name.empty() ? std::filesystem::path(L"playlist.m3u8") : name);
                    writeUpload(file, *body);
                    return server.importPlaylist(file);
                }();
                respond(s, 200, "OK", "application/json", json(imported).dump());
            } else if (request.first == "GET" && path == "/playlist") {
                respond(s, 200, "OK", "audio/x-mpegurl", server.playlistText(number(query, "id")));
            } else if (request.first == "POST" && path == "/upload") {
                const auto file = uploadPath(pathFromUtf8(textOf(query, "name")).filename());
                writeUpload(file, *body);
                respond(s, 200, "OK", "application/json", json{{"path", utf8Of(file)}}.dump());
            } else if (request.first == "GET" && path == "/upload") {
                const auto wanted = textOf(query, "path");
                if (!kept(wanted)) {
                    respond(s, 403, "Forbidden", "text/plain", "not a file the Server keeps for its Control points");
                    return;
                }
                respond(s, 200, "OK", "application/octet-stream", readFile(pathFromUtf8(wanted)));
            } else if (request.first == "GET" && path == "/diagnostic") {
                const auto file = uploadPath(L"diagnostic.zip");
                server.writeDiagnosticBundle(file, textOf(query, "paths") == "1", textOf(query, "version"));
                const auto zip = readFile(file);
                std::filesystem::remove(file);
                respond(s, 200, "OK", "application/zip", zip);
            } else {
                respond(s, 404, "Not Found", "text/plain", "no such resource");
            }
        } catch (const std::invalid_argument&) {
            respondError(s, 400, "Bad Request", std::current_exception());
        } catch (const json::exception&) {
            respondError(s, 400, "Bad Request", std::current_exception());
        } catch (const std::exception&) {
            respondError(s, 500, "Internal Server Error", std::current_exception());
        }
    }

    std::filesystem::path uploadsFolder() const {
        return options.uploads.empty() ? std::filesystem::temp_directory_path() / L"camelplayer-api" : options.uploads;
    }

    bool kept(const std::string& pathUtf8) const {
        std::error_code error;
        const auto file = std::filesystem::weakly_canonical(pathFromUtf8(pathUtf8), error);
        const auto folder = std::filesystem::weakly_canonical(uploadsFolder(), error);
        if (error || !std::filesystem::is_regular_file(file, error)) return false;
        const auto inside = std::mismatch(folder.begin(), folder.end(), file.begin(), file.end()).first == folder.end();
        if (inside) return true;
        const auto settings = server.snapshot().settings;
        return !pathUtf8.empty() &&
               (pathUtf8 == settings.convolution.file || std::ranges::any_of(settings.outputs, [&](const SavedOutput& output) {
                    return output.dsp.convolution.file == pathUtf8;
                }));
    }

    // A file of its own in the uploads folder for `name`.
    std::filesystem::path uploadPath(const std::filesystem::path& name) {
        auto folder = uploadsFolder();
        std::filesystem::create_directories(folder);
        static std::atomic<uint64_t> next{0};
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        return folder / pathFromUtf8(std::to_string(stamp) + "-" + std::to_string(++next) + "-" +
                                     (name.empty() ? std::string("upload") : utf8Of(name)));
    }
};

ApiServer::ApiServer(LocalServer& server, Options options) : impl_(std::make_shared<Impl>(server, std::move(options))) {
    impl_->listen();
    // An event already on its way when the server goes still finds what it needs.
    impl_->observer = server.addObserver([weak = std::weak_ptr<Impl>(impl_)](const Event& event) {
        const auto impl = weak.lock();
        if (!impl) return;
        std::lock_guard lock(impl->mutex);
        for (auto& [id, client] : impl->clients)
            if (client.session) client.session->push(event);
    });
    impl_->acceptor = std::thread([impl = impl_.get()] { impl->accept(); });
}

ApiServer::~ApiServer() {
    impl_->server.removeObserver(impl_->observer);
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stopping = true;
        platform::closeSocket(impl_->listener);
        for (auto& [id, client] : impl_->clients)
            if (client.connection)
                client.connection->shut(1001);
            else if (client.socket != platform::kNoSocket)
                platform::endBothWays(client.socket);
    }
    impl_->acceptor.join();
    for (auto& [id, client] : impl_->clients) client.thread.join();
}

uint16_t ApiServer::port() const {
    return impl_->port;
}

size_t ApiServer::connections() const {
    return impl_->sessions.load();
}

std::string ApiServer::pairingCode() {
    return impl_->pairings.newCode(nowMs());
}

nlohmann::json ApiServer::pairedDevices() const {
    return impl_->devicesJson();
}

bool ApiServer::revoke(const std::string& device) {
    const bool done = impl_->pairings.revoke(device);
    impl_->close(device);
    return done;
}

void ApiServer::resetOwner() {
    impl_->pairings.resetOwner();
    impl_->close({});
}

bool ApiServer::codeRequired() const {
    return impl_->pairings.codeRequired();
}

void ApiServer::requireCode(bool required) {
    impl_->pairings.requireCode(required);
}

} // namespace camel::server
