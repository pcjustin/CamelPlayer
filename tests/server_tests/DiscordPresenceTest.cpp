// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Discord Rich Presence (docs/Plan.md §8.4) against a stand-in Discord pipe, a stand-in cloudflared and a fake web server.
#include "FakeHttp.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "Common/platform/ChildProcess.h"
#include "Common/platform/LocalPipe.h"
#include "Common/platform/Paths.h"
#include "Common/platform/TextEncoding.h"
#include "Common/platform/win/WideText.h"
#include "OutputBridge/CaptureOutput.h"
#include "Server/Integration/CoverTunnel.h"
#include "Server/Integration/DiscordPresence.h"
#include "Server/Integration/DiscordRpc.h"
#include "Server/Playback/LocalServer.h"
#include "Server/Remote/ApiServer.h"
#include "Server/Remote/RemoteServer.h"
#include "Server/Support/Http.h"
#include "Server/Support/Updates.h"
#include "TestUtil.h"

using namespace camel;
using namespace camel::server;
using json = nlohmann::json;

namespace {

bool waitFor(const std::function<bool()>& condition, std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

std::string pipePrefix(const char* test) {
    return platform::localPipeName("camel-test-discord-" + std::to_string(platform::processId()) + "-" + test + "-");
}

#if defined(_WIN32)
// One Discord session on <prefix>0: READY after the handshake, and an answer to every command with its nonce.
class FakeDiscord {
public:
    explicit FakeDiscord(const std::string& prefix) : name_(toWide(prefix + "0")) {
        pipe_ = CreateNamedPipeW(name_.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536,
                                 65536, 0, nullptr);
        EXPECT_NE(pipe_, INVALID_HANDLE_VALUE);
        thread_ = std::thread([this] { serve(); });
    }
    ~FakeDiscord() {
        // A client that never came would leave ConnectNamedPipe waiting.
        if (!connected_) {
            const HANDLE unblock =
                CreateFileW(name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (unblock != INVALID_HANDLE_VALUE) CloseHandle(unblock);
        }
        thread_.join();
        CloseHandle(pipe_);
    }
    FakeDiscord(const FakeDiscord&) = delete;
    FakeDiscord& operator=(const FakeDiscord&) = delete;

    std::vector<std::pair<uint32_t, json>> frames() const {
        std::lock_guard lock(mutex_);
        return frames_;
    }
    // The activities of the SET_ACTIVITY commands so far; null for a cleared one.
    std::vector<json> activities() const {
        std::vector<json> result;
        for (const auto& [op, body] : frames())
            if (op == 1 && body.value("cmd", "") == "SET_ACTIVITY")
                result.push_back(body["args"].contains("activity") ? body["args"]["activity"] : json());
        return result;
    }

private:
    void serve() {
        if (!ConnectNamedPipe(pipe_, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
        connected_ = true;
        for (;;) {
            uint32_t header[2]{};
            if (!read(reinterpret_cast<char*>(header), sizeof(header))) break;
            std::string payload(header[1], '\0');
            if (!read(payload.data(), header[1])) break;
            const auto body = json::parse(payload, nullptr, false);
            {
                std::lock_guard lock(mutex_);
                frames_.emplace_back(header[0], body);
            }
            if (header[0] == 0)
                reply({{"cmd", "DISPATCH"}, {"evt", "READY"}, {"data", {{"v", 1}}}});
            else if (header[0] == 1)
                reply({{"cmd", body["cmd"]}, {"evt", nullptr}, {"nonce", body["nonce"]}, {"data", json::object()}});
        }
        DisconnectNamedPipe(pipe_);
    }
    bool read(char* data, DWORD size) {
        while (size > 0) {
            DWORD got = 0;
            if (!ReadFile(pipe_, data, size, &got, nullptr) || got == 0) return false;
            data += got;
            size -= got;
        }
        return true;
    }
    void reply(const json& body) {
        const std::string payload = body.dump();
        uint32_t header[2] = {1, uint32_t(payload.size())};
        std::string frame(reinterpret_cast<const char*>(header), sizeof(header));
        frame += payload;
        DWORD written = 0;
        WriteFile(pipe_, frame.data(), DWORD(frame.size()), &written, nullptr);
    }

    std::wstring name_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::atomic<bool> connected_{false};
    mutable std::mutex mutex_;
    std::vector<std::pair<uint32_t, json>> frames_;
    std::thread thread_;
};
#else
// One Discord session on <prefix>0: READY after the handshake, and an answer to every command with its nonce.
class FakeDiscord {
public:
    explicit FakeDiscord(const std::string& prefix) : path_(prefix + "0") {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        path_.copy(address.sun_path, sizeof(address.sun_path) - 1);
        unlink(path_.c_str());
        listener_ = socket(AF_UNIX, SOCK_STREAM, 0);
        EXPECT_EQ(bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
        listen(listener_, 1);
        thread_ = std::thread([this] { serve(); });
    }
    ~FakeDiscord() {
        close(listener_);
        thread_.join();
        unlink(path_.c_str());
    }
    FakeDiscord(const FakeDiscord&) = delete;
    FakeDiscord& operator=(const FakeDiscord&) = delete;

    std::vector<std::pair<uint32_t, json>> frames() const {
        std::lock_guard lock(mutex_);
        return frames_;
    }
    // The activities of the SET_ACTIVITY commands so far; null for a cleared one.
    std::vector<json> activities() const {
        std::vector<json> result;
        for (const auto& [op, body] : frames())
            if (op == 1 && body.value("cmd", "") == "SET_ACTIVITY")
                result.push_back(body["args"].contains("activity") ? body["args"]["activity"] : json());
        return result;
    }

private:
    void serve() {
        client_ = accept(listener_, nullptr, nullptr);
        if (client_ < 0) return;
        const int on = 1;
        setsockopt(client_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
        for (;;) {
            uint32_t header[2]{};
            if (!read(reinterpret_cast<char*>(header), sizeof(header))) break;
            std::string payload(header[1], '\0');
            if (!read(payload.data(), header[1])) break;
            const auto body = json::parse(payload, nullptr, false);
            {
                std::lock_guard lock(mutex_);
                frames_.emplace_back(header[0], body);
            }
            if (header[0] == 0)
                reply({{"cmd", "DISPATCH"}, {"evt", "READY"}, {"data", {{"v", 1}}}});
            else if (header[0] == 1)
                reply({{"cmd", body["cmd"]}, {"evt", nullptr}, {"nonce", body["nonce"]}, {"data", json::object()}});
        }
        close(client_);
    }
    bool read(char* data, size_t size) const {
        while (size > 0) {
            const auto got = recv(client_, data, size, 0);
            if (got <= 0) return false;
            data += got;
            size -= size_t(got);
        }
        return true;
    }
    void reply(const json& body) const {
        const std::string payload = body.dump();
        uint32_t header[2] = {1, uint32_t(payload.size())};
        std::string frame(reinterpret_cast<const char*>(header), sizeof(header));
        frame += payload;
        send(client_, frame.data(), frame.size(), 0);
    }

    std::string path_;
    int listener_ = -1, client_ = -1;
    mutable std::mutex mutex_;
    std::vector<std::pair<uint32_t, json>> frames_;
    std::thread thread_;
};
#endif

DiscordClient::Options fastOptions(const char* test) {
    DiscordClient::Options options;
    options.pipePrefix = pipePrefix(test);
    options.clientId = "test-client";
    options.reconnect = std::chrono::milliseconds(100);
    options.retry = std::chrono::milliseconds(100);
    options.merge = std::chrono::milliseconds(10);
    options.timeout = std::chrono::milliseconds(1000);
    return options;
}

DiscordActivity sampleActivity() {
    DiscordActivity activity;
    activity.title = "Welcome Back to Night City";
    activity.artists = "Tsuneo Imahori";
    activity.album = "Cyberpunk: Edgerunners 2";
    activity.smallImage = "bitperfect";
    activity.smallText = "FLAC 24-bit 96 kHz · Bit-perfect";
    activity.startMs = 1'000'000;
    activity.endMs = 1'146'000;
    return activity;
}

#if defined(_WIN32)
std::filesystem::path systemFile(const wchar_t* name) {
    wchar_t folder[MAX_PATH]{};
    GetSystemDirectoryW(folder, MAX_PATH);
    return std::filesystem::path(folder) / name;
}
#endif

} // namespace

TEST(DiscordPresence, TextsStayWithinDiscordsLimits) {
    EXPECT_EQ(discordText(""), "");
    EXPECT_EQ(discordText("A"), "A ");
    EXPECT_EQ(discordText("Ab"), "Ab");
    EXPECT_EQ(platform::utf16FromUtf8(discordText(std::string(200, 'x'))).size(), 128u);
    // A character outside the BMP is never cut in half.
    std::string emoji;
    for (int i = 0; i < 70; ++i) emoji += "\xF0\x9F\x8E\xB5";
    const auto cut = platform::utf16FromUtf8(discordText(emoji));
    EXPECT_EQ(cut.size(), 128u);
    EXPECT_FALSE(cut.back() >= 0xD800 && cut.back() <= 0xDBFF);
}

TEST(DiscordPresence, ActivityListensWithTheTitleInTheFriendsList) {
    const auto activity = json::parse(discordActivityJson(sampleActivity()));
    EXPECT_EQ(activity["type"], 2);
    EXPECT_EQ(activity["status_display_type"], 2);
    EXPECT_EQ(activity["details"], "Welcome Back to Night City");
    EXPECT_EQ(activity["state"], "Tsuneo Imahori");
    EXPECT_EQ(activity["timestamps"]["start"], 1'000'000);
    EXPECT_EQ(activity["timestamps"]["end"], 1'146'000);
    EXPECT_EQ(activity["assets"]["large_image"], "camelplayer");
    EXPECT_EQ(activity["assets"]["large_text"], "Cyberpunk: Edgerunners 2");
    EXPECT_EQ(activity["assets"]["small_image"], "bitperfect");
    EXPECT_EQ(activity["assets"]["small_text"], "FLAC 24-bit 96 kHz · Bit-perfect");
    EXPECT_FALSE(activity.contains("buttons"));

    auto withCover = sampleActivity();
    withCover.largeImage = "https://a-b.trycloudflare.com/k.jpg";
    withCover.endMs = 0;
    const auto covered = json::parse(discordActivityJson(withCover, false));
    EXPECT_EQ(covered["assets"]["large_image"], "https://a-b.trycloudflare.com/k.jpg");
    EXPECT_FALSE(covered["timestamps"].contains("end"));
    EXPECT_FALSE(covered.contains("status_display_type"));
}

TEST(DiscordPresence, OnlyChangesAndSeeksNeedAnUpdate) {
    const auto shown = sampleActivity();
    auto drifted = shown;
    drifted.startMs += 3000;
    drifted.endMs += 3000;
    EXPECT_FALSE(discordActivityChanged(shown, drifted));
    auto seeked = shown;
    seeked.startMs -= 30'000;
    seeked.endMs -= 30'000;
    EXPECT_TRUE(discordActivityChanged(shown, seeked));
    auto other = shown;
    other.title = "Another";
    EXPECT_TRUE(discordActivityChanged(shown, other));
    auto covered = shown;
    covered.largeImage = "https://x.trycloudflare.com/k.jpg";
    EXPECT_TRUE(discordActivityChanged(shown, covered));
    EXPECT_TRUE(discordActivityChanged(shown, std::nullopt));
    EXPECT_FALSE(discordActivityChanged(std::nullopt, std::nullopt));
}

TEST(DiscordPresence, ActivityFollowsThePlayingEntryAndPathState) {
    Snapshot snapshot;
    snapshot.queueEntryId = 7;
    QueueEntry entry{7, TrackSource("C:/music/Boat.flac")};
    entry.title = "Boat";
    entry.artist = "Ed Sheeran";
    entry.album = "- (Deluxe)";
    snapshot.queue.entries = QueueEntries{entry};
    auto& playback = snapshot.playback;
    playback.state = PlaybackState::Playing;
    playback.pathUtf8 = "C:/music/Boat.flac";
    playback.format = audio::AudioFormat::Flac;
    playback.source = audio::SourceInfo{96000, 2, 24, 0, std::nullopt};
    playback.position = uint64_t{96000} * 10;
    playback.total = uint64_t{96000} * 185;
    playback.plan = audio::OutputPlan{};
    DiscordTexts texts;
    texts.bitPerfect = "Bit-perfect";

    const auto activity = discordActivity(snapshot, texts, 1'000'000);
    ASSERT_TRUE(activity);
    EXPECT_EQ(activity->title, "Boat");
    EXPECT_EQ(activity->artists, "Ed Sheeran");
    EXPECT_EQ(activity->album, "- (Deluxe)");
    EXPECT_EQ(activity->startMs, 990'000);
    EXPECT_EQ(activity->endMs, 1'175'000);
    EXPECT_EQ(activity->smallImage, "bitperfect");
    EXPECT_EQ(activity->smallText, "FLAC 24-bit 96 kHz · Bit-perfect");

    playback.source->sampleRate = 44100;
    playback.plan->state = audio::PipelineState::Processed;
    texts.processed = "已處理";
    EXPECT_EQ(discordActivity(snapshot, texts, 0)->smallText, "FLAC 24-bit 44.1 kHz · 已處理");
    // A file outside the queue's metadata shows its name.
    snapshot.queueEntryId = 8;
    EXPECT_EQ(discordActivity(snapshot, texts, 0)->title, "Boat");
    playback.state = PlaybackState::Paused;
    EXPECT_FALSE(discordActivity(snapshot, texts, 0));
}

TEST(DiscordPresence, ClientHandshakesShowsAndClears) {
    FakeDiscord discord(pipePrefix("show"));
    DiscordClient client(fastOptions("show"));
    client.setEnabled(true);
    ASSERT_TRUE(waitFor([&] { return client.state() == DiscordClient::State::Connected; }));
    client.show(sampleActivity());
    ASSERT_TRUE(waitFor([&] {
        const auto activities = discord.activities();
        return !activities.empty() && activities.back().is_object();
    }));
    const auto frames = discord.frames();
    EXPECT_EQ(frames.front().first, 0u);
    EXPECT_EQ(frames.front().second["client_id"], "test-client");
    EXPECT_EQ(discord.activities().back()["details"], "Welcome Back to Night City");
    // Position updates within a seek's tolerance send nothing more.
    const auto sent = discord.activities().size();
    auto drifted = sampleActivity();
    drifted.startMs += 1000;
    client.show(drifted);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_EQ(discord.activities().size(), sent);
    client.show(std::nullopt);
    ASSERT_TRUE(waitFor([&] { return discord.activities().back().is_null(); }));
    client.setEnabled(false);
    EXPECT_TRUE(waitFor([&] { return client.state() == DiscordClient::State::Off; }));
}

TEST(DiscordPresence, ClientWaitsForDiscordToStart) {
    DiscordClient client(fastOptions("late"));
    client.setEnabled(true);
    client.show(sampleActivity());
    ASSERT_TRUE(waitFor([&] { return client.state() == DiscordClient::State::Searching; }));
    FakeDiscord discord(pipePrefix("late"));
    ASSERT_TRUE(waitFor([&] { return client.state() == DiscordClient::State::Connected; }));
    EXPECT_TRUE(waitFor([&] {
        const auto activities = discord.activities();
        return !activities.empty() && activities.back().is_object();
    }));
    client.setEnabled(false);
    EXPECT_TRUE(waitFor([&] { return client.state() == DiscordClient::State::Off; }));
}

// Covers turned off and on again while the same track plays: its cover is loaded again and shown, rather than the
// text waiting out the cover's time and going without it.
#if defined(_WIN32)
TEST(DiscordPresence, TheCoverComesBackWhenCoversAreTurnedOffAndOn) {
    FakeDiscord discord(pipePrefix("cover-again"));
    const auto cmd = systemFile(L"cmd.exe");
    CoverTunnel::Options tunnel;
    tunnel.sha256 = update::sha256File(cmd);
    tunnel.command = [](const std::filesystem::path& executable, uint16_t) {
        return "\"" + utf8Of(executable) +
               R"(" /c "echo Your quick Tunnel: https://test-tunnel.trycloudflare.com && ping -n 60 127.0.0.1 > nul")";
    };
    tunnel.settle = {};
    std::atomic<int> loads = 0;
    DiscordPresence presence(
        cmd,
        [&](const std::string&, const CancellationToken&) {
            ++loads;
            return std::vector<uint8_t>{0xFF, 0xD8, 0xFF, 0xD9};
        },
        fastOptions("cover-again"), tunnel);
    Snapshot snapshot;
    snapshot.queueEntryId = 1;
    snapshot.playback.state = PlaybackState::Playing;
    snapshot.playback.pathUtf8 = "C:/music/Boat.flac";
    const auto coveredSince = [&](size_t from) {
        const auto activities = discord.activities();
        for (size_t i = from; i < activities.size(); ++i)
            if (activities[i].is_object() && activities[i].contains("assets") &&
                activities[i]["assets"].value("large_image", "").starts_with("https://"))
                return true;
        return false;
    };
    presence.configure({true, true});
    ASSERT_TRUE(waitFor([&] {
        presence.observe(snapshot);
        return coveredSince(0);
    }));
    presence.configure({true, false});
    ASSERT_TRUE(waitFor([&] {
        presence.observe(snapshot);
        const auto activities = discord.activities();
        return activities.back().is_object() && activities.back()["assets"].value("large_image", "") == "camelplayer";
    }));
    const auto shown = discord.activities().size();
    presence.configure({true, true});
    EXPECT_TRUE(waitFor(
        [&] {
            presence.observe(snapshot);
            return coveredSince(shown);
        },
        std::chrono::seconds(8)));
    EXPECT_EQ(loads, 2);
}
#endif

// A Discord that takes the handshake and never answers it does not hold up closing for the handshake's wait.
#if defined(_WIN32)
TEST(DiscordPresence, ClosingDoesNotWaitForADiscordThatNeverAnswers) {
    const auto name = toWide(pipePrefix("silent") + "0");
    const HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                         65536, 65536, 0, nullptr);
    ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
    std::atomic<bool> connected = false;
    std::thread silent([&] {
        if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
        connected = true;
        char buffer[256];
        DWORD read = 0;
        while (ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) && read) {
        }
    });
    auto options = fastOptions("silent");
    options.timeout = std::chrono::seconds(5);
    auto client = std::make_unique<DiscordClient>(options);
    client->setEnabled(true);
    ASSERT_TRUE(waitFor([&] { return connected.load(); }));
    const auto start = std::chrono::steady_clock::now();
    client.reset();
    const auto closing = std::chrono::steady_clock::now() - start;
    silent.join();
    CloseHandle(pipe);
    EXPECT_LT(closing, std::chrono::seconds(1));
}
#endif

// A Discord that answers and then stops reading its pipe, frozen, leaves a write waiting once the pipe is full: closing
// does not wait for it, or CamelPlayer would not end.
#if defined(_WIN32)
TEST(DiscordPresence, ClosingDoesNotWaitForADiscordThatStoppedReading) {
    const auto name = toWide(pipePrefix("frozen") + "0");
    const HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 64,
                                         64, 0, nullptr);
    ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
    std::atomic<bool> frozen = false;
    std::thread discord([&] {
        if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
        uint32_t header[2]{};
        DWORD read = 0;
        if (!ReadFile(pipe, header, sizeof(header), &read, nullptr)) return;
        std::string handshake(header[1], '\0');
        if (!ReadFile(pipe, handshake.data(), header[1], &read, nullptr)) return;
        const std::string ready = R"({"cmd":"DISPATCH","evt":"READY"})";
        const uint32_t reply[2] = {1, uint32_t(ready.size())};
        DWORD written = 0;
        WriteFile(pipe, reply, sizeof(reply), &written, nullptr);
        WriteFile(pipe, ready.data(), DWORD(ready.size()), &written, nullptr);
        frozen = true;
    });
    auto client = std::make_unique<DiscordClient>(fastOptions("frozen"));
    client->setEnabled(true);
    ASSERT_TRUE(waitFor([&] { return frozen.load(); }));
    DiscordActivity activity;
    activity.title = std::string(100, 'x');
    activity.artists = std::string(100, 'y');
    client->show(activity);
    ASSERT_TRUE(waitFor([&] { return client->state() == DiscordClient::State::Connected; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // the activity's write waits on the full pipe
    std::atomic<bool> closed = false;
    std::thread closing([&] {
        client.reset();
        closed = true;
    });
    const bool quick = waitFor([&] { return closed.load(); }, std::chrono::seconds(3));
    discord.join();
    CloseHandle(pipe); // releases a write still waiting, so a failing test still ends
    closing.join();
    EXPECT_TRUE(quick) << "closing waited for a Discord that stopped reading";
}
#endif

// A download stuck waiting for its server ends as soon as it is cancelled, not when WinHTTP gives up on it.
TEST(CoverTunnel, ADownloadStuckWaitingEndsWhenCancelled) {
#if defined(_WIN32)
    WSADATA wsa;
    ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsa), 0);
#endif
    const platform::Socket listener = platform::openTcp(); // takes connections and never answers
    ASSERT_FALSE(platform::bindTo(listener, {platform::kLoopbackAddress, 0}));
    ASSERT_TRUE(platform::listenAt(listener, 4));
    const auto url = "http://127.0.0.1:" + std::to_string(platform::boundTo(listener).value_or(platform::Endpoint{}).port) +
                     "/cloudflared.exe";
    CancellationToken cancel;
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        cancel.cancel();
    });
    const auto start = std::chrono::steady_clock::now();
    EXPECT_THROW(http::get(url, "application/octet-stream", cancel, 1 << 20), std::runtime_error);
    const auto took = std::chrono::steady_clock::now() - start;
    canceller.join();
    platform::closeSocket(listener);
#if defined(_WIN32)
    WSACleanup();
#endif
    EXPECT_LT(took, std::chrono::seconds(2));
}

TEST(CoverTunnel, FindsTheQuickTunnelInCloudflaredsOutput) {
    EXPECT_EQ(quickTunnelUrl("2026-11-01T05:00:00Z INF |  https://calm-lake-bird.trycloudflare.com  |"),
              "https://calm-lake-bird.trycloudflare.com");
    EXPECT_FALSE(quickTunnelUrl("Requesting new quick Tunnel on trycloudflare.com..."));
    EXPECT_FALSE(quickTunnelUrl("POST https://api.trycloudflare.com/tunnel"));
}

#if defined(_WIN32)
TEST(CoverTunnel, ServesTheCoverWhilePlayingAndStopsWhenIdle) {
    const auto cmd = systemFile(L"cmd.exe");
    std::atomic<uint16_t> port{0};
    CoverTunnel::Options options;
    options.executable = cmd;
    options.sha256 = update::sha256File(cmd);
    options.settle = {};
    options.idle = std::chrono::milliseconds(500);
    options.command = [&](const std::filesystem::path& executable, uint16_t local) {
        port = local;
        return "\"" + utf8Of(executable) +
               R"(" /c "echo Your quick Tunnel: https://test-tunnel.trycloudflare.com && ping -n 60 127.0.0.1 > nul")";
    };
    CoverTunnel tunnel(options);
    const std::vector<uint8_t> cover = {0xFF, 0xD8, 0xFF, 0xE0, 'J', 'F', 'I', 'F', 0xFF, 0xD9};
    tunnel.serve(cover);
    tunnel.setEnabled(true);
    EXPECT_EQ(tunnel.url(), "");
    tunnel.setPlaying(true);
    ASSERT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Ready; }));
    const auto url = tunnel.url();
    ASSERT_TRUE(url.starts_with("https://test-tunnel.trycloudflare.com/"));
    ASSERT_TRUE(url.ends_with(".jpg"));
    const auto path = url.substr(std::string("https://test-tunnel.trycloudflare.com").size());
    const auto local = "http://127.0.0.1:" + std::to_string(port.load());
    const auto served = http::get(local + path, "image/jpeg", {}, 1 << 20);
    EXPECT_EQ(served.status, 200u);
    EXPECT_EQ(std::vector<uint8_t>(served.body.begin(), served.body.end()), cover);
    EXPECT_EQ(http::get(local + "/other.jpg", "image/jpeg", {}, 1 << 20).status, 404u);
    tunnel.setPlaying(false);
    EXPECT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Off && tunnel.url().empty(); }));
}

// A socket the program closes is not held open in cloudflared, which would keep its far end from hearing it closed.
TEST(CoverTunnel, CloudflaredHoldsNoneOfTheProgramsSockets) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); // inheritable, as Winsock makes it
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    ASSERT_EQ(listen(listener, 4), 0);
    int size = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);

    const auto cmd = systemFile(L"cmd.exe");
    CoverTunnel::Options options;
    options.executable = cmd;
    options.sha256 = update::sha256File(cmd);
    options.settle = {};
    options.command = [&](const std::filesystem::path& executable, uint16_t) {
        return "\"" + utf8Of(executable) +
               R"(" /c "echo Your quick Tunnel: https://test-tunnel.trycloudflare.com && ping -n 60 127.0.0.1 > nul")";
    };
    CoverTunnel tunnel(options);
    tunnel.serve({0xFF, 0xD8, 0xFF, 0xD9});
    tunnel.setEnabled(true);
    tunnel.setPlaying(true);
    ASSERT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Ready; }));
    closesocket(listener);

    const SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const bool stillListening = connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    closesocket(probe);
    EXPECT_FALSE(stillListening) << "cloudflared still holds a listening socket the program closed";
    WSACleanup();
}
#endif

#if !defined(_WIN32)
// An address asked for before Cloudflare's DNS has it is "not found" for a minute, for Discord too.
TEST(CoverTunnel, TheAddressIsGivenOutOnceItHasSettled) {
    CoverTunnel::Options options;
    options.executable = "/bin/sh";
    options.sha256 = update::sha256File(options.executable);
    options.settle = std::chrono::milliseconds(700);
    options.command = [](const std::filesystem::path&, uint16_t) {
        return std::string(R"(/bin/sh -c "echo https://test-tunnel.trycloudflare.com; exec sleep 60")");
    };
    CoverTunnel tunnel(options);
    tunnel.serve({0xFF, 0xD8, 0xFF, 0xD9});
    tunnel.setEnabled(true);
    const auto before = std::chrono::steady_clock::now();
    tunnel.setPlaying(true);
    ASSERT_TRUE(waitFor([&] { return !tunnel.url().empty(); }));
    EXPECT_GE(std::chrono::steady_clock::now() - before, options.settle);
    EXPECT_EQ(tunnel.status().state, CoverTunnel::State::Ready);
}

// Discord keeps a failed fetch of a new tunnel's address for about half a minute, so the cover gets another address once.
TEST(CoverTunnel, ACoverNobodyFetchedIsOfferedAgainOnce) {
    for (const bool fetched : {false, true}) {
        std::atomic<uint16_t> port{0};
        CoverTunnel::Options options;
        options.executable = "/bin/sh";
        options.sha256 = update::sha256File(options.executable);
        options.settle = {};
        options.offerAgain = std::chrono::milliseconds(1000);
        options.answers = [](const std::string&, const std::stop_token&) { return true; };
        options.command = [&](const std::filesystem::path&, uint16_t local) {
            port = local;
            return std::string(R"(/bin/sh -c "echo https://test-tunnel.trycloudflare.com; exec sleep 60")");
        };
        CoverTunnel tunnel(options);
        tunnel.serve({0xFF, 0xD8, 0xFF, 0xD9});
        tunnel.setEnabled(true);
        tunnel.setPlaying(true);
        ASSERT_TRUE(waitFor([&] { return !tunnel.url().empty(); }));
        const auto first = tunnel.url();
        if (fetched) {
            const auto path = first.substr(std::string("https://test-tunnel.trycloudflare.com").size());
            EXPECT_EQ(http::get("http://127.0.0.1:" + std::to_string(port.load()) + path, "image/jpeg", {}, 1 << 20).status,
                      200u);
        }
        EXPECT_EQ(waitFor([&] { return tunnel.url() != first; }, std::chrono::milliseconds(2500)), !fetched);
        const auto second = tunnel.url();
        EXPECT_FALSE(waitFor([&] { return tunnel.url() != second; }, std::chrono::milliseconds(2500)));
    }
}

// Cloudflare named a tunnel its DNS never had, while cloudflared stayed connected and Discord got 502 for every cover.
TEST(CoverTunnel, OneWhoseAddressNeverAnswersIsReplaced) {
    std::atomic<int> starts{0};
    CoverTunnel::Options options;
    options.executable = "/bin/sh";
    options.sha256 = update::sha256File(options.executable);
    options.settle = {};
    options.restart = std::chrono::milliseconds(50);
    options.offerAgain = std::chrono::milliseconds(300);
    options.answers = [](const std::string& address, const std::stop_token&) {
        return address.find("tunnel-1") == std::string::npos;
    };
    options.command = [&](const std::filesystem::path&, uint16_t) {
        return R"(/bin/sh -c "echo https://tunnel-)" + std::to_string(++starts) + R"(.trycloudflare.com; exec sleep 60")";
    };
    CoverTunnel tunnel(options);
    tunnel.serve({0xFF, 0xD8, 0xFF, 0xD9});
    tunnel.setEnabled(true);
    tunnel.setPlaying(true);
    ASSERT_TRUE(waitFor([&] { return tunnel.url().starts_with("https://tunnel-1."); }));
    EXPECT_TRUE(waitFor([&] { return tunnel.url().starts_with("https://tunnel-2."); }, std::chrono::seconds(3)));
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    EXPECT_EQ(starts, 2);
}

// As when Cloudflare refuses another tunnel for now, which asking again every few seconds would only prolong.
TEST(CoverTunnel, OneThatEndsWithoutAnAddressIsNotStartedAgainAtOnce) {
    std::atomic<int> starts{0};
    CoverTunnel::Options options;
    options.executable = "/bin/sh";
    options.sha256 = update::sha256File(options.executable);
    options.restart = std::chrono::milliseconds(100);
    options.command = [&](const std::filesystem::path&, uint16_t) {
        ++starts;
        return std::string(R"(/bin/sh -c "echo quick tunnel provisioning failed")");
    };
    CoverTunnel tunnel(options);
    tunnel.setEnabled(true);
    tunnel.setPlaying(true);
    ASSERT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Failed; }, std::chrono::seconds(3)));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    EXPECT_EQ(starts, 1);
}

// cloudflared for the Mac comes in a .tgz: checked before it is unpacked, and again as the program that runs.
TEST(CoverTunnel, TheMacsArchiveIsCheckedUnpackedAndRun) {
    const auto folder = testutil::tempDir() / "cover tunnel archive"; // a space, as in Application Support
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto program = folder / "cloudflared", archive = folder / "cloudflared.tgz";
    std::ofstream(program) << "#!/bin/sh\necho 'Your quick Tunnel: https://test-tunnel.trycloudflare.com'\nexec sleep 60\n";
    std::filesystem::permissions(program, std::filesystem::perms::owner_all);
    const auto packed =
        platform::runForItsOutput("/usr/bin/tar -czf \"" + archive.string() + "\" -C \"" + folder.string() + "\" cloudflared");
    ASSERT_TRUE(packed && packed->exitCode == 0);
    std::ifstream file(archive, std::ios::binary);
    testutil::FakeHttp web;
    web.route("/cloudflared.tgz", std::string(std::istreambuf_iterator<char>(file), {}));

    const auto stateWith = [&](const std::string& archiveSha256, const std::string& sha256) {
        CoverTunnel::Options options;
        options.executable = cloudflaredIn(folder / "data");
        options.downloadUrl = web.base() + "/cloudflared.tgz";
        options.archiveSha256 = archiveSha256;
        options.settle = {};
        options.sha256 = sha256;
        CoverTunnel tunnel(options);
        tunnel.serve({0xFF, 0xD8, 0xFF, 0xD9});
        tunnel.setEnabled(true);
        tunnel.setPlaying(true);
        EXPECT_TRUE(waitFor([&] {
            const auto state = tunnel.status().state;
            return state == CoverTunnel::State::Failed || state == CoverTunnel::State::Ready;
        })) << tunnel.status().error;
        return tunnel.status().state;
    };
    const auto wrong = std::string(64, '0');
    EXPECT_EQ(stateWith(wrong, update::sha256File(program)), CoverTunnel::State::Failed);
    EXPECT_FALSE(std::filesystem::exists(cloudflaredIn(folder / "data")));
    EXPECT_EQ(stateWith(update::sha256File(archive), wrong), CoverTunnel::State::Failed);
    // The one unpacked is kept, not downloaded again.
    EXPECT_EQ(stateWith(wrong, update::sha256File(program)), CoverTunnel::State::Ready);
    EXPECT_EQ(web.requests().size(), 2U);
}
#endif

TEST(CoverTunnel, DownloadsCloudflaredOnlyWhenItsChecksumMatches) {
    testutil::FakeHttp web;
    const std::string binary = "not really cloudflared";
    web.route("/cloudflared.exe", binary);
    const auto folder = testutil::tempDir() / "cover-tunnel-download";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto reference = folder / "reference";
    std::ofstream(reference, std::ios::binary) << binary;

    CoverTunnel::Options wrong;
    wrong.executable = folder / "tools" / "cloudflared.exe";
    wrong.downloadUrl = web.base() + "/cloudflared.exe";
    wrong.sha256 = std::string(64, '0');
    wrong.archiveSha256.clear();
    {
        CoverTunnel tunnel(wrong);
        tunnel.setEnabled(true);
        tunnel.setPlaying(true);
        ASSERT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Failed; }));
        EXPECT_NE(tunnel.status().error.find("SHA-256"), std::string::npos);
    }
    EXPECT_FALSE(std::filesystem::exists(wrong.executable));

    auto right = wrong;
    right.sha256 = update::sha256File(reference);
    {
        CoverTunnel tunnel(right);
        tunnel.setEnabled(true);
        tunnel.setPlaying(true);
        // The download lands and is checked; the stand-in is no program, so starting it then fails.
        ASSERT_TRUE(waitFor([&] { return std::filesystem::exists(right.executable); }));
        ASSERT_TRUE(waitFor([&] { return tunnel.status().state == CoverTunnel::State::Failed; }));
        EXPECT_NE(tunnel.status().error.find("did not start"), std::string::npos);
    }
    EXPECT_EQ(update::sha256File(right.executable), right.sha256);
}

// A Control point runs Discord of its own (docs/Plan.md §17.8): what the zone it follows plays, with its own settings
// and its own texts, while the Server's Discord stays as the Server's settings have it.
TEST(DiscordPresence, AControlPointShowsTheZoneItFollowsOnItsOwnDiscord) {
    const auto dir = testutil::tempDir() / "discord-control-point" /
                     (std::to_string(platform::processId()) + "-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    Settings server;
    server.autoplay = false;
    server.wasapi.deviceId = "zone-1";
    for (int i = 1; i <= 2; ++i) {
        SavedOutput output;
        output.backend = Backend::Wasapi;
        output.id = output.wasapi.deviceId = "zone-" + std::to_string(i);
        output.name = "Zone " + std::to_string(i);
        output.enabled = true;
        output.zone.autoplay = false;
        server.outputs.push_back(output);
    }
    LocalServer local(fromJson(toJson(server)), {}, [&](const Settings& settings) {
        audio::CaptureOptions options;
        options.file = dir / (settings.wasapi.deviceId + ".raw");
        options.accepts = [](const audio::DeviceFormat& f) { return f.type == audio::SampleType::Int32; };
        options.realtime = true;
        return audio::createCaptureOutput(options);
    });
    local.waitIdle();
    ApiServer::Options served;
    served.port = 0;
    served.portsToTry = 1;
    served.loopbackOnly = true;
    served.serverId = "test-server";
    served.serverName = "Test PC";
    served.pairings = dir / "pairings.json";
    ApiServer api(local, served);

    Settings own;
    own.discord.enabled = true;
    saveSettings(own, dir / "control-point.json");
    FakeDiscord discord(pipePrefix("control-point"));
    RemoteServer::Options options;
    options.host = "127.0.0.1";
    options.port = api.port();
    options.cache = dir / "cache";
    options.token = RemoteServer::pair("127.0.0.1", api.port(), "Laptop", "").token;
    options.ownSettings = dir / "control-point.json";
    options.discord = fastOptions("control-point");
    RemoteServer point(options);
    point.setDiscordTexts({"Bit-perfect here", "Lossless here", "Processed here", "Lossy here"});
    ASSERT_TRUE(waitFor([&] { return point.discordStatus().connection == DiscordConnection::Connected; }));
    EXPECT_EQ(local.discordStatus().connection, DiscordConnection::Off);

    Command play;
    play.kind = CommandKind::QueueReplace;
    play.sources.emplace_back(utf8Of(testutil::testFile("16-44.1k")));
    point.submit(play);
    ASSERT_TRUE(waitFor([&] {
        const auto activities = discord.activities();
        return !activities.empty() && activities.back().is_object();
    }));
    const auto shown = discord.activities().back();
    EXPECT_NE(shown.dump().find(" here"), std::string::npos) << shown.dump();
    const auto followed = point.snapshot().selectedZone;
    const auto& zones = local.snapshot().zones;
    const auto zone = std::ranges::find(zones, followed, &ZoneSnapshot::id);
    ASSERT_NE(zone, zones.end());
    EXPECT_EQ(zone->playback.state, PlaybackState::Playing);

    auto off = point.snapshot().settings;
    off.discord.enabled = false;
    Command apply;
    apply.kind = CommandKind::ApplySettings;
    apply.settings = off;
    point.submit(apply);
    EXPECT_TRUE(waitFor([&] { return point.discordStatus().connection == DiscordConnection::Off; }));
    EXPECT_FALSE(loadSettings(dir / "control-point.json").discord.enabled);
    point.shutdown();
    local.shutdown();
}
