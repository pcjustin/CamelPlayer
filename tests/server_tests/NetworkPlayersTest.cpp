// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

#include "FakeHttp.h"
#include "FakeRenderer.h"
#include "Common/platform/Process.h"
#include "Common/platform/Sockets.h"
#include "Common/platform/TextEncoding.h"
#if defined(_WIN32)
#include "Common/platform/win/AdapterAddresses.h"
#include "Common/platform/win/FirewallRule.h"
#endif
#include "Server/Network/PlayerEvents.h"
#include "Server/Network/PlayerFinder.h"
#include "Server/Network/PlayerLink.h"
#include "Server/Network/PlayerVolume.h"
#include "Server/Support/Http.h"

#if defined(_WIN32)
#include <windows.h>
#include <netfw.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

using namespace camel::server;
using namespace camel::server::upnp;
using namespace std::chrono_literals;
using testutil::FakeRenderer;
using testutil::RendererKind;

namespace {

bool waitFor(const std::function<bool()>& check, std::chrono::milliseconds limit = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (check()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return check();
}

FinderOptions optionsFor(const FakeRenderer& renderer, std::chrono::milliseconds interval = 100ms) {
    FinderOptions options;
    options.addresses = [] { return std::vector{camel::platform::kLoopbackAddress}; };
    options.searchHost = "127.0.0.1";
    options.searchPort = renderer.ssdpPort();
    options.notifyPort = 0;
    options.searchInterval = interval;
    return options;
}

constexpr LinkOptions kQuick{50ms, 2, 1800, 500};

class Events {
public:
    void operator()(const PlayerEvent& event) {
        std::scoped_lock lock(mutex_);
        events_.push_back(event);
    }
    bool saw(PlayerEventKind kind) const {
        std::scoped_lock lock(mutex_);
        return std::ranges::any_of(events_, [&](const PlayerEvent& e) { return e.kind == kind; });
    }
    bool waitFor(PlayerEventKind kind) const {
        return ::waitFor([&] { return saw(kind); });
    }
    std::optional<PlayerEvent> find(PlayerEventKind kind) const {
        std::scoped_lock lock(mutex_);
        const auto found = std::ranges::find_if(events_, [&](const PlayerEvent& e) { return e.kind == kind; });
        return found == events_.end() ? std::nullopt : std::optional(*found);
    }
    size_t count(PlayerEventKind kind) const {
        std::scoped_lock lock(mutex_);
        return size_t(std::ranges::count_if(events_, [&](const PlayerEvent& e) { return e.kind == kind; }));
    }

private:
    mutable std::mutex mutex_;
    std::vector<PlayerEvent> events_;
};

std::function<void(const PlayerEvent&)> into(const std::shared_ptr<Events>& events) {
    return [events](const PlayerEvent& event) { (*events)(event); };
}

PlayerDescription describe(const FakeRenderer& renderer) {
    auto description = parseDescription(renderer.descriptionXml(), renderer.location());
    if (!description) throw std::logic_error("the fake's description does not parse");
    return *description;
}

camel::platform::Socket connectedTo(const std::string& url, camel::platform::Ipv4 from = camel::platform::kLoopbackAddress) {
    const auto hostStart = url.find("://") + 3, colon = url.find(':', hostStart);
    const auto socket = camel::platform::openTcp();
    camel::platform::bindTo(socket, {from, 0});
    const auto host = camel::platform::ipv4FromText(url.substr(hostStart, colon - hostStart));
    const auto port = uint16_t(std::strtol(url.c_str() + colon + 1, nullptr, 10));
    EXPECT_EQ(camel::platform::connectWithin(socket, {host.value_or(camel::platform::kLoopbackAddress), port}, 2s),
              camel::platform::Reach::Connected);
    camel::platform::setBlocking(socket, true);
    return socket;
}

class SlowSender {
public:
    SlowSender(const std::string& url, camel::platform::Ipv4 from)
        : socket_(connectedTo(url, from)), thread_([this](const std::stop_token& stop) {
              for (int i = 0; i < 60 && !stop.stop_requested(); ++i) {
                  if (camel::platform::sendSome(socket_, "N") <= 0) return;
                  std::this_thread::sleep_for(500ms);
              }
          }) {}
    ~SlowSender() {
        thread_.request_stop();
        thread_.join();
        camel::platform::closeSocket(socket_);
    }
    SlowSender(const SlowSender&) = delete;
    SlowSender& operator=(const SlowSender&) = delete;

private:
    camel::platform::Socket socket_;
    std::jthread thread_;
};

class OneAnswer {
public:
    explicit OneAnswer(std::function<void(camel::platform::Socket, const std::stop_token&)> answer)
        : listener_(camel::platform::openTcp()), thread_([this, answer = std::move(answer)](const std::stop_token& stop) {
              for (;;) {
                  const auto client = camel::platform::acceptFrom(listener_);
                  if (client == camel::platform::kNoSocket) return;
                  char buffer[4096];
                  camel::platform::receiveSome(client, buffer, sizeof buffer);
                  answer(client, stop);
                  camel::platform::endSending(client);
                  camel::platform::closeSocket(client);
              }
          }) {}
    ~OneAnswer() {
        thread_.request_stop();
        camel::platform::closeSocket(listener_);
        thread_.join();
    }
    OneAnswer(const OneAnswer&) = delete;
    OneAnswer& operator=(const OneAnswer&) = delete;
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/d.xml"; }

private:
    static uint16_t listening(camel::platform::Socket socket) {
        EXPECT_FALSE(camel::platform::bindTo(socket, {camel::platform::kLoopbackAddress, 0}));
        const auto bound = camel::platform::boundTo(socket);
        EXPECT_TRUE(camel::platform::listenAt(socket, 8));
        return bound ? bound->port : uint16_t(0);
    }

    camel::platform::SocketsInUse sockets_;
    camel::platform::Socket listener_;
    uint16_t port_ = listening(listener_);
    std::jthread thread_;
};

} // namespace

TEST(UpnpMessages, ToldApartByTheServicesAPlayerOffers) {
    const FakeRenderer av(RendererKind::UpnpAv), openHome(RendererKind::OpenHome);
    EXPECT_EQ(describe(av).protocol, PlayerProtocol::UpnpAv);
    EXPECT_EQ(describe(openHome).protocol, PlayerProtocol::OpenHome);
    EXPECT_EQ(describe(av).name, "Fake Player");
    EXPECT_EQ(describe(av).udn, "uuid:fake-renderer");
    EXPECT_NE(describe(av).service("RenderingControl"), nullptr);
    EXPECT_EQ(describe(av).service("Playlist"), nullptr);
}

// A player that names itself in GBK or Latin-1: its name is made valid UTF-8 as it comes in, so it can be shown and saved.
TEST(UpnpMessages, ANameThatIsNotUtf8IsMadeValidAsItComesIn) {
    const FakeRenderer latin(RendererKind::UpnpAv, "uuid:latin", "Caf\xE9 Player");
    const auto name = describe(latin).name;
    EXPECT_TRUE(camel::platform::isUtf8(name)) << name;
    EXPECT_TRUE(name.starts_with("Caf"));
    EXPECT_TRUE(name.ends_with(" Player"));
}

TEST(UpnpMessages, ADeviceWithoutPlaybackIsNotAPlayer) {
    EXPECT_FALSE(parseDescription(
        R"(<root><device><UDN>uuid:nas</UDN><serviceList><service><serviceType>urn:schemas-upnp-org:service:ContentDirectory:1</serviceType><controlURL>/c</controlURL></service></serviceList></device></root>)",
        "http://192.168.1.2/d.xml"));
    EXPECT_FALSE(parseDescription("not xml", "http://192.168.1.2/d.xml"));
}

TEST(UpnpMessages, FindsARendererEmbeddedInARootDevice) {
    const auto player = parseDescription(
        R"(<root><device><UDN>uuid:root</UDN><deviceList><device><UDN>uuid:inner</UDN><friendlyName>Inner</friendlyName><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>ctl</controlURL><eventSubURL>/evt</eventSubURL></service></serviceList></device></deviceList></device></root>)",
        "http://192.168.1.2:8080/dir/d.xml");
    ASSERT_TRUE(player);
    EXPECT_EQ(player->udn, "uuid:inner");
    EXPECT_EQ(player->service("AVTransport")->controlUrl, "http://192.168.1.2:8080/dir/ctl");
    EXPECT_EQ(player->service("AVTransport")->eventUrl, "http://192.168.1.2:8080/evt");
}

TEST(UpnpMessages, ARelativeUrlStaysOnTheHostOfALocationWithoutAPath) {
    const auto controlUrlOf = [](const std::string& given) {
        const auto player = parseDescription(
            "<root><device><UDN>uuid:x</UDN><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1"
            "</serviceType><controlURL>" +
                given + "</controlURL></service></serviceList></device></root>",
            "http://192.168.1.66");
        return player ? player->service("AVTransport")->controlUrl : std::string();
    };
    EXPECT_EQ(controlUrlOf("ctl/AVTransport"), "http://192.168.1.66/ctl/AVTransport");
    EXPECT_EQ(controlUrlOf("127.0.0.1:8080/x"), "http://192.168.1.66/127.0.0.1:8080/x");
}

TEST(UpnpMessages, ARedirectOfADeviceIsNotFollowed) {
    testutil::FakeHttp elsewhere;
    elsewhere.route("/other", "reached");
    const std::string target = elsewhere.base() + "/other";
    const OneAnswer device([&](camel::platform::Socket client, const std::stop_token&) {
        camel::platform::sendSome(client, "HTTP/1.1 302 Found\r\nLocation: " + target +
                                              "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    EXPECT_EQ(http::send("GET", device.url(), "", "", 3000, 4096).status, 302U);
    EXPECT_TRUE(elsewhere.requests().empty());
}

TEST(UpnpMessages, AControlUrlOnAnotherHostIsNotUsed) {
    const auto player = parseDescription(
        R"(<root><device><UDN>uuid:x</UDN><serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>http://203.0.113.9/ctl</controlURL></service></serviceList></device></root>)",
        "http://192.168.1.2/d.xml");
    EXPECT_FALSE(player);
}

// Some OpenHome players give https control addresses: a request to one opens with TLS, not with the request in clear.
TEST(UpnpMessages, AnHttpsControlAddressIsSpokenToOverTls) {
    const camel::platform::SocketsInUse sockets;
    const camel::platform::Socket listener = camel::platform::openTcp();
    ASSERT_FALSE(camel::platform::bindTo(listener, {camel::platform::kLoopbackAddress, 0}));
    ASSERT_TRUE(camel::platform::listenAt(listener, 1));
    std::thread sender([port = camel::platform::boundTo(listener).value_or(camel::platform::Endpoint{}).port] {
        try {
            http::send("POST", "https://127.0.0.1:" + std::to_string(port) + "/ctl", "", "body", 2000, 4096);
        } catch (const std::exception&) {
        }
    });
    const camel::platform::Socket client = camel::platform::acceptFrom(listener);
    char first = 0;
    const int read = camel::platform::receiveSome(client, &first, 1);
    camel::platform::closeSocket(client);
    camel::platform::closeSocket(listener);
    sender.join();
    ASSERT_EQ(read, 1);
    EXPECT_EQ(uint8_t(first), 0x16) << "the request began with '" << first << "', not a TLS handshake";
}

// The DMP-A6's server answers one request on a connection and keeps it open without saying it will close. WinHTTP kept
// such a connection for the next request to the player, even one from another session, and the player closed it unanswered
// (WinHTTP's 12152): GetMute right after GetVolume failed every few seconds.
TEST(UpnpMessages, APlayerThatAnswersOneRequestPerConnectionAnswersRequestsInARow) {
    const camel::platform::SocketsInUse sockets;
    const camel::platform::Socket listener = camel::platform::openTcp();
    ASSERT_FALSE(camel::platform::bindTo(listener, {camel::platform::kLoopbackAddress, 0}));
    ASSERT_TRUE(camel::platform::listenAt(listener, 8));
    std::thread server([listener] {
        constexpr auto kClosed = camel::platform::kNoSocket;
        std::vector<std::thread> connections;
        for (camel::platform::Socket client; (client = camel::platform::acceptFrom(listener)) != kClosed;)
            connections.emplace_back([client] {
                camel::platform::setReceiveTimeout(client,
                                                   std::chrono::milliseconds(3000)); // a connection the client keeps is let go
                std::string data;
                bool answered = false;
                char buffer[4096];
                for (int read; (read = camel::platform::receiveSome(client, buffer, sizeof(buffer))) > 0;) {
                    data.append(buffer, size_t(read));
                    const auto end = data.find("\r\n\r\n");
                    if (end == std::string::npos) continue;
                    std::string head = data.substr(0, end);
                    std::ranges::transform(head, head.begin(), [](unsigned char c) { return char(tolower(c)); });
                    const auto length = head.find("content-length:");
                    const size_t body = length == std::string::npos ? 0 : std::stoul(head.substr(length + 15));
                    if (data.size() < end + 4 + body) continue;
                    if (std::exchange(answered, true)) break; // a second request on the connection is closed unanswered
                    const std::string reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
                    camel::platform::sendSome(client, reply);
                    data.erase(0, end + 4 + body);
                    if (head.find("connection: close") != std::string::npos) break;
                }
                camel::platform::closeSocket(client);
            });
        for (auto& connection : connections) connection.join();
    });
    const std::string url =
        "http://127.0.0.1:" + std::to_string(camel::platform::boundTo(listener).value_or(camel::platform::Endpoint{}).port) +
        "/ctl";
    for (int request = 0; request < 3; ++request) {
        std::string answer;
        try {
            answer = http::send("POST", url, "SOAPACTION: \"x\"", "body", 2000, 4096).body;
        } catch (const std::exception& e) {
            answer = e.what();
        }
        EXPECT_EQ(answer, "ok") << "request " << request + 1;
    }
    camel::platform::closeSocket(listener);
    server.join();
}

TEST(UpnpMessages, ReadsSearchAnswersAndAnnouncements) {
    const auto answer = parseSsdp("HTTP/1.1 200 OK\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\nUSN: "
                                  "uuid:a::urn:x\r\nLocation: http://192.168.1.5/d.xml\r\n\r\n");
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->kind, SsdpKind::Response);
    EXPECT_EQ(answer->udn, "uuid:a");
    EXPECT_EQ(answer->location, "http://192.168.1.5/d.xml");
    const auto bye = parseSsdp(
        "NOTIFY * HTTP/1.1\r\nNT: urn:schemas-upnp-org:device:MediaRenderer:1\r\nNTS: ssdp:byebye\r\nUSN: uuid:a::urn:x\r\n\r\n");
    ASSERT_TRUE(bye);
    EXPECT_EQ(bye->kind, SsdpKind::ByeBye);
    EXPECT_FALSE(
        parseSsdp("HTTP/1.1 200 OK\r\nST: upnp:rootdevice\r\nUSN: uuid:a\r\nLOCATION: http://192.168.1.5/d.xml\r\n\r\n"));
}

TEST(UpnpMessages, ReadingAMessageKeepsNoCopyOfIt) {
    const auto privateBytes = [] { return int64_t(camel::platform::processMemory().privateBytes); };
    const std::string notXml(kMaxMessageBytes, 'x');
    const int64_t before = privateBytes();
    for (int i = 0; i < 1000; ++i) EXPECT_FALSE(parseXml(notXml));
    EXPECT_LT(privateBytes() - before, 500 * int64_t(kMaxMessageBytes));
}

TEST(UpnpMessages, ALocationOutsideTheLocalNetworkIsIgnored) {
    for (const char* location :
         {"http://203.0.113.9/d.xml", "https://192.168.1.5/d.xml", "http://example.com/d.xml", "file:///c:/x"})
        EXPECT_FALSE(parseSsdp(
            std::string("HTTP/1.1 200 OK\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\nUSN: uuid:a\r\nLOCATION: ") +
            location + "\r\n\r\n"))
            << location;
    for (const char* location : {"http://10.0.0.1/", "http://172.16.0.1/", "http://192.168.0.1:80/", "http://169.254.1.1/"})
        EXPECT_TRUE(isLanUrl(location)) << location;
    EXPECT_FALSE(isLanUrl("http://172.32.0.1/"));
}

// WinHTTP takes what comes before an '@' for a user name and password, and connects to the host after it.
TEST(UpnpMessages, ALocationWithUserInfoIsIgnored) {
    for (const char* location : {"http://192.168.1.5:80@example.com/desc.xml", "http://192.168.1.5@example.com/desc.xml",
                                 "http://user:secret@192.168.1.5/desc.xml"}) {
        EXPECT_FALSE(isLanUrl(location)) << location;
        EXPECT_FALSE(parseSsdp(
            std::string("HTTP/1.1 200 OK\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\nUSN: uuid:a\r\nLOCATION: ") +
            location + "\r\n\r\n"))
            << location;
    }
}

// A message on the network must not make CamelPlayer ask this machine's own services for anything.
TEST(UpnpMessages, ALoopbackLocationIsIgnored) {
    for (const char* location : {"http://127.0.0.1/", "http://127.1.2.3:8080/d.xml"}) {
        EXPECT_FALSE(isLanUrl(location)) << location;
        EXPECT_FALSE(parseSsdp(
            std::string("HTTP/1.1 200 OK\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\nUSN: uuid:a\r\nLOCATION: ") +
            location + "\r\n\r\n"))
            << location;
    }
}

TEST(UpnpMessages, ADocumentTypeDefinitionIsRefused) {
    EXPECT_FALSE(parseXml(R"(<!DOCTYPE a [<!ENTITY b "c">]><a>&b;</a>)"));
}

TEST(UpnpMessages, BuildsAndReadsSoap) {
    const auto request = soapRequest("urn:x:service:AVTransport:1", "Seek", {{"Target", "a<b&c"}});
    EXPECT_NE(request.find("<Target>a&lt;b&amp;c</Target>"), std::string::npos);
    const auto parsed = parseXml(request);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->child("Body")->child("Seek")->childText("Target"), "a<b&c");

    const auto fault = parseSoapReply(
        500,
        R"(<s:Envelope xmlns:s="x"><s:Body><s:Fault><detail><UPnPError><errorCode>718</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>)");
    EXPECT_FALSE(fault.ok);
    EXPECT_EQ(fault.errorCode, 718);
    const auto good =
        parseSoapReply(200, R"(<s:Envelope xmlns:s="x"><s:Body><u:R xmlns:u="y"><Value>5</Value></u:R></s:Body></s:Envelope>)");
    EXPECT_TRUE(good.ok);
    EXPECT_EQ(good.values.at("Value"), "5");
}

TEST(UpnpMessages, OnlyTheMasterChannelOfAnEventIsRead) {
    const auto values = upnp::parseLastChange(
        R"(<Event><InstanceID val="0"><Volume channel="Master" val="40"/><Volume channel="LF" val="90"/><Volume Channel="RF" val="80"/><Mute channel="Master" val="1"/></InstanceID></Event>)");
    EXPECT_EQ(values.at("Volume"), "40");
    EXPECT_EQ(values.at("Mute"), "1");
}

TEST(UpnpMessages, ReadsTimesAsTheyAreWritten) {
    EXPECT_EQ(parseDuration("0:01:30"), 90000U);
    EXPECT_EQ(parseDuration("01:00:00.500"), 3600500U);
    EXPECT_EQ(parseDuration("0:00:01.5"), 1500U);
    EXPECT_FALSE(parseDuration("NOT_IMPLEMENTED"));
    EXPECT_EQ(formatDuration(3661000), "1:01:01");
}

#if defined(_WIN32)
TEST(FirewallTest, TheRuleIsForThisProgramOnPrivateNetworksOnly) {
    const auto arguments = camel::platform::firewallRuleArguments(L"C:\\Program Files\\Camel\\CamelPlayer.exe");
    EXPECT_NE(arguments.find("dir=in"), std::string::npos);
    EXPECT_NE(arguments.find("action=allow"), std::string::npos);
    EXPECT_NE(arguments.find("profile=private"), std::string::npos);
    EXPECT_NE(arguments.find("program=\"C:\\Program Files\\Camel\\CamelPlayer.exe\""), std::string::npos);
    EXPECT_EQ(arguments.find("profile=public"), std::string::npos);
}

// The rule as Windows keeps it for the built CamelPlayer, which this PC has: any remote address, so a Control point on
// another subnet or over a VPN reaches it by a typed address, and the private profile alone (docs/Plan.md §17.8).
TEST(FirewallTest, TheRuleReadBackTakesAnyAddressOnPrivateNetworksOnly) {
    wchar_t self[MAX_PATH];
    ASSERT_GT(GetModuleFileNameW(nullptr, self, MAX_PATH), 0U);
    const auto program = std::filesystem::path(self).parent_path().parent_path() / L"App" / L"CamelPlayer.exe";
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const auto rule = camel::platform::firewallRuleFor(program);
    const auto missing = camel::platform::firewallRuleFor(L"C:\\nowhere\\CamelPlayer.exe");
    if (SUCCEEDED(com)) CoUninitialize();
    EXPECT_FALSE(missing);
    if (!rule) GTEST_SKIP() << "no rule for " << program.string() << " on this PC";
    EXPECT_EQ(rule->profiles, NET_FW_PROFILE2_PRIVATE);
    EXPECT_EQ(rule->remoteAddresses, "*");
}

// Started elevated, so it is never looked for where others could have put one of that name, the current directory first.
TEST(FirewallTest, NetshIsStartedFromTheSystemDirectory) {
    wchar_t system[MAX_PATH];
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    ASSERT_GT(length, 0U);
    EXPECT_EQ(camel::platform::firewallTool(), std::filesystem::path(system, system + length) / L"netsh.exe");
    EXPECT_EQ(GetFileAttributesW(camel::platform::firewallTool().c_str()) & FILE_ATTRIBUTE_DIRECTORY, 0U) << "it is there";
}
#endif

TEST(PlayerFollowerTest, FollowsThePlayersOwnPausePlayAndStop) {
    PlayerFollower follower;
    follower.expect({"a", "b", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    EXPECT_EQ(follower.observe(seen, 0ms), (std::vector<PlayerEvent>{{PlayerEventKind::Playing}}));
    EXPECT_TRUE(follower.observe(seen, 10ms).empty());
    seen.state = TransportState::Paused;
    EXPECT_EQ(follower.observe(seen, 20ms), (std::vector<PlayerEvent>{{PlayerEventKind::Paused}}));
    seen.state = TransportState::Stopped;
    EXPECT_EQ(follower.observe(seen, 30ms), (std::vector<PlayerEvent>{{PlayerEventKind::Stopped}}));
}

// RelTime has whole seconds and a report can come late, so a late one and the one on time after it can be further
// apart than the margin while the player plays on: neither is a seek (the KECES, 2026-11-22).
TEST(PlayerFollowerTest, ALateReportFollowedByOneOnTimeIsNoSeek) {
    PlayerFollower follower;
    follower.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    const auto at = [&](uint64_t positionMs, std::chrono::milliseconds now) {
        seen.positionMs = positionMs;
        return follower.observe(seen, now);
    };
    at(60000, 0ms);
    EXPECT_TRUE(at(59000, 1000ms).empty()) << "late, within the margin";
    EXPECT_TRUE(at(62000, 1900ms).empty()) << "on time";
    EXPECT_TRUE(at(63000, 2900ms).empty());
    EXPECT_TRUE(at(60000, 3900ms).empty()) << "late, past the margin";
    EXPECT_TRUE(at(65000, 4900ms).empty()) << "on time";
    EXPECT_TRUE(at(66000, 5900ms).empty());
}

// A seek made on the player itself, with its remote or its app, is followed once the next report bears it out.
TEST(PlayerFollowerTest, ReportsASeekOnlyWhenThePositionJumps) {
    PlayerFollower follower;
    follower.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    seen.positionMs = 10000;
    EXPECT_EQ(follower.observe(seen, 0ms).size(), 1U); // Playing
    seen.positionMs = 15000;
    EXPECT_TRUE(follower.observe(seen, 5000ms).empty());
    seen.positionMs = 60000;
    EXPECT_TRUE(follower.observe(seen, 6000ms).empty());
    seen.positionMs = 61000;
    EXPECT_EQ(follower.observe(seen, 7000ms), (std::vector<PlayerEvent>{{PlayerEventKind::Seeked, 61000}}));
    seen.positionMs = 5000;
    EXPECT_TRUE(follower.observe(seen, 8000ms).empty());
    seen.positionMs = 6000;
    EXPECT_EQ(follower.observe(seen, 9000ms), (std::vector<PlayerEvent>{{PlayerEventKind::Seeked, 6000}}));
    seen.positionMs = 7000;
    EXPECT_TRUE(follower.observe(seen, 10000ms).empty());
}

// The DMP-A6 once ran through every 24-bit stream several times faster than it played, until it was reset: a position
// running well ahead of the clock is reported, once, and nothing is followed after it.
TEST(PlayerFollowerTest, APositionRunningAheadOfTheClockIsReported) {
    PlayerFollower follower;
    follower.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    std::vector<PlayerEvent> events;
    for (uint64_t at = 0; at <= 3000; at += 500) {
        seen.positionMs = at * 4;
        for (const auto& event : follower.observe(seen, std::chrono::milliseconds(at)))
            if (event.kind != PlayerEventKind::Playing) events.push_back(event);
    }
    EXPECT_EQ(events, (std::vector<PlayerEvent>{{PlayerEventKind::RunsAhead}}));
    seen.state = TransportState::Paused;
    EXPECT_TRUE(follower.observe(seen, 3500ms).empty());
}

// Twice as fast is found too, given longer; the clock's own pace, a second late now and then, is not.
TEST(PlayerFollowerTest, APositionAtTwiceTheClocksPaceIsReportedAndOneAtItsPaceIsNot) {
    PlayerFollower fast;
    PlayerFollower steady;
    fast.expect({"a", "", ""});
    steady.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    bool ran = false;
    for (uint64_t at = 0; at <= 20000; at += 500) {
        seen.positionMs = at * 2;
        for (const auto& event : fast.observe(seen, std::chrono::milliseconds(at)))
            ran = ran || event.kind == PlayerEventKind::RunsAhead;
        seen.positionMs = (at % 4000 == 0 && at ? at - 1300 : at) / 1000 * 1000;
        for (const auto& event : steady.observe(seen, std::chrono::milliseconds(at)))
            EXPECT_EQ(event.kind, PlayerEventKind::Playing) << at;
    }
    EXPECT_TRUE(ran);
}

// One report off the course that the next one does not bear out is neither a seek nor what the next is measured from.
TEST(PlayerFollowerTest, AStrayReportIsNoSeek) {
    PlayerFollower follower;
    follower.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Paused;
    seen.positionMs = 30000;
    follower.observe(seen, 0ms);
    seen.positionMs = 90000;
    EXPECT_TRUE(follower.observe(seen, 500ms).empty());
    seen.positionMs = 30000;
    EXPECT_TRUE(follower.observe(seen, 1000ms).empty());
    seen.positionMs = 30000;
    EXPECT_TRUE(follower.observe(seen, 1500ms).empty());
}

// Near the start of the next track, whether the player said it moved on or only its position shows it, is no seek.
TEST(PlayerFollowerTest, AReportNearTheStartAfterAChangeOfTrackIsNoSeek) {
    PlayerFollower follower;
    follower.expect({"a", "b", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    seen.positionMs = 178000;
    follower.observe(seen, 0ms);
    seen.track = "b";
    seen.positionMs = 0;
    EXPECT_EQ(follower.observe(seen, 1000ms), (std::vector<PlayerEvent>{{PlayerEventKind::NextTrack}}));
    seen.positionMs = 1000;
    EXPECT_TRUE(follower.observe(seen, 2000ms).empty());
    seen.positionMs = 2000;
    EXPECT_TRUE(follower.observe(seen, 3000ms).empty());

    follower.expectNext("c");
    seen.track.reset();
    seen.positionMs = 179000;
    EXPECT_TRUE(follower.observe(seen, 180000ms).empty());
    seen.positionMs = 500; // the next track, which the player still reports as the one before
    EXPECT_TRUE(follower.observe(seen, 181000ms).empty());
    follower.advance();
    seen.positionMs = 1500;
    EXPECT_TRUE(follower.observe(seen, 182000ms).empty());
    seen.positionMs = 2500;
    EXPECT_TRUE(follower.observe(seen, 183000ms).empty());
}

TEST(PlayerFollowerTest, AStoppedPlayersPositionIsNotASeek) {
    PlayerFollower follower;
    follower.expect({"a", "", ""});
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    seen.positionMs = 1000;
    follower.observe(seen, 0ms);
    seen.state = TransportState::Stopped; // a Linkplay module then reports the track's length
    seen.positionMs = 211000;
    const auto events = follower.observe(seen, 100ms);
    EXPECT_EQ(events, (std::vector<PlayerEvent>{{PlayerEventKind::Stopped}}));
    seen.state = TransportState::Playing;
    seen.positionMs = 0;
    EXPECT_EQ(follower.observe(seen, 200ms), (std::vector<PlayerEvent>{{PlayerEventKind::Playing}}));
}

TEST(PlayerFollowerTest, ThePositionRightAfterANewTrackIsNotASeek) {
    PlayerFollower follower;
    follower.expectLoaded({"a", "", ""}, 0ms);
    PlayerObservation seen;
    seen.state = TransportState::Playing;
    seen.positionMs = 200000; // of what it played before
    follower.observe(seen, 100ms);
    seen.positionMs = 0;
    EXPECT_TRUE(follower.observe(seen, 200ms).empty());
}

TEST(PlayerFollowerTest, FollowsTheNextTrackWhileThePlayerSettles) {
    PlayerFollower follower;
    follower.expectLoaded({"a", "", ""}, 0ms);
    follower.expectNext("b");
    PlayerObservation seen;
    seen.track = "played before";
    EXPECT_TRUE(follower.observe(seen, 100ms).empty());
    seen.track = "b";
    EXPECT_EQ(follower.observe(seen, 1000ms), (std::vector<PlayerEvent>{{PlayerEventKind::NextTrack}}));
}

TEST(PlayerFollowerTest, MovesThroughNextAndPrevious) {
    PlayerFollower follower;
    follower.expect({"a", "b", "z"});
    PlayerObservation seen;
    seen.track = "b";
    EXPECT_EQ(follower.observe(seen, 0ms), (std::vector<PlayerEvent>{{PlayerEventKind::NextTrack}}));
    seen.track = "a";
    EXPECT_EQ(follower.observe(seen, 3100ms), (std::vector<PlayerEvent>{{PlayerEventKind::PreviousTrack}}));
    EXPECT_TRUE(follower.observe(seen, 3200ms).empty());
}

// A report of the track just left, queued before the change or from a player's other path, is no Previous.
TEST(PlayerFollowerTest, TheTrackJustLeftReportedAgainIsNoPrevious) {
    PlayerFollower follower;
    follower.expect({"a", "b", ""});
    PlayerObservation seen;
    seen.track = "b";
    EXPECT_EQ(follower.observe(seen, 0ms), (std::vector<PlayerEvent>{{PlayerEventKind::NextTrack}}));
    seen.track = "a";
    EXPECT_TRUE(follower.observe(seen, 10ms).empty());
    EXPECT_TRUE(follower.observe(seen, 2000ms).empty());
    seen.track = "b";
    EXPECT_TRUE(follower.observe(seen, 2100ms).empty());
}

TEST(PlayerFollowerTest, AfterAdvancingTheOldTrackIsNoLongerNewsAndTheNextStillIs) {
    PlayerFollower follower;
    follower.expect({"a", "b", ""});
    follower.advance();
    PlayerObservation seen;
    seen.track = "a"; // the DMP-A6 reports it long after the change
    EXPECT_TRUE(follower.observe(seen, 0ms).empty());
    seen.track = "b";
    EXPECT_TRUE(follower.observe(seen, 10ms).empty());
    follower.expectNext("c");
    seen.track = "c";
    EXPECT_EQ(follower.observe(seen, 20ms), (std::vector<PlayerEvent>{{PlayerEventKind::NextTrack}}));
    seen.track = "other";
    EXPECT_EQ(follower.observe(seen, 30ms), (std::vector<PlayerEvent>{{PlayerEventKind::TakenOver}}));
}

// A player just given a track can still report the source it was on, as it can the track it played.
TEST(PlayerFollowerTest, TheSourceAPlayerWasOnIsNoTakeoverWhileItSettles) {
    PlayerFollower follower;
    follower.expectLoaded({"a", "", ""}, 0ms);
    PlayerObservation seen;
    seen.otherSource = true;
    EXPECT_TRUE(follower.observe(seen, 100ms).empty());
    EXPECT_EQ(follower.observe(seen, 3100ms), (std::vector<PlayerEvent>{{PlayerEventKind::TakenOver}}));
}

TEST(PlayerFollowerTest, AnotherTrackIsATakeoverAndThenItIsSilent) {
    PlayerFollower follower;
    follower.expect({"a", "b", ""});
    PlayerObservation seen;
    seen.track = "spotify:track";
    EXPECT_EQ(follower.observe(seen, 0ms), (std::vector<PlayerEvent>{{PlayerEventKind::TakenOver}}));
    seen.state = TransportState::Playing;
    EXPECT_TRUE(follower.observe(seen, 10ms).empty());
    EXPECT_TRUE(follower.lost().empty());

    follower.expect({"c", "", ""});
    EXPECT_EQ(follower.lost(), (std::vector<PlayerEvent>{{PlayerEventKind::Lost}}));
}

TEST(PlayerFollowerTest, BeforeAnythingIsExpectedNoTrackIsATakeover) {
    PlayerFollower follower;
    PlayerObservation seen;
    seen.track = "what it played before";
    EXPECT_TRUE(follower.observe(seen, 0ms).empty());
}

// More adapters than the first guess has room for, as Hyper-V switches and VPNs add, still give every address.
#if defined(_WIN32)
TEST(LocalAddressesTest, AListLongerThanTheFirstGuessIsReadWhole) {
    const auto addresses = camel::platform::localAddresses();
    ASSERT_FALSE(addresses.empty()) << "this machine has no adapter up";
    const auto fromSmall = camel::platform::adapterAddresses(64);
    EXPECT_EQ(fromSmall, addresses);
}
#endif

TEST(PlayerFinderTest, FindsAPlayerThroughSsdpAndKnowsItsKind) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    std::atomic<int> changes = 0;
    PlayerFinder finder(optionsFor(renderer), [&] { ++changes; });
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    const auto player = finder.players().front();
    EXPECT_EQ(player.description.udn, "uuid:fake-renderer");
    EXPECT_EQ(player.description.name, "Fake Player");
    EXPECT_EQ(player.location, renderer.location());
    EXPECT_TRUE(waitFor([&] { return changes >= 1; }));
}

TEST(PlayerFinderTest, FindsAnOpenHomePlayer) {
    FakeRenderer renderer(RendererKind::OpenHome);
    PlayerFinder finder(optionsFor(renderer), {});
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    EXPECT_EQ(finder.players().front().description.protocol, PlayerProtocol::OpenHome);
}

TEST(PlayerFinderTest, APlayerWithSeveralAddressesIsListedOnce) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.answerAlsoFrom("http://127.0.0.1:1/unreachable.xml");
    PlayerFinder finder(optionsFor(renderer), {});
    ASSERT_TRUE(waitFor([&] { return !finder.players().empty(); }));
    ASSERT_TRUE(waitFor([&] { return renderer.searches() >= 6; }));
    ASSERT_EQ(finder.players().size(), 1U);
    EXPECT_EQ(finder.players().front().location, renderer.location());
}

TEST(PlayerFinderTest, ByeByeForgetsAPlayerAndAliveFindsItAgain) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.goQuiet();
    PlayerFinder finder(optionsFor(renderer, 60s), {});
    renderer.announce(finder.notifyPort(), "ssdp:alive");
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    renderer.announce(finder.notifyPort(), "ssdp:byebye");
    ASSERT_TRUE(waitFor([&] { return finder.players().empty(); }));
    renderer.announce(finder.notifyPort(), "ssdp:alive");
    EXPECT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
}

TEST(PlayerFinderTest, APlayerThatDisappearsIsForgotten) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    PlayerFinder finder(optionsFor(renderer, 50ms), {});
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    renderer.disappear();
    EXPECT_TRUE(waitFor([&] { return finder.players().empty(); }));
}

TEST(PlayerFinderTest, WithoutANetworkNoPlayerIsForgottenAndItsReturnStartsASearch) {
    auto renderer = std::make_unique<FakeRenderer>(RendererKind::UpnpAv);
    std::atomic<bool> up = true;
    const auto addresses = [&] {
        return up ? std::vector{camel::platform::kLoopbackAddress} : std::vector<camel::platform::Ipv4>();
    };
    FinderOptions options = optionsFor(*renderer);
    options.addresses = addresses;
    PlayerFinder finder(options, {});
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    up = false;
    std::this_thread::sleep_for(1100ms);
    renderer.reset();
    std::this_thread::sleep_for(600ms);
    EXPECT_EQ(finder.players().size(), 1U);
    up = true;
    EXPECT_TRUE(waitFor([&] { return finder.players().empty(); }));

    up = false;
    const auto searched = camel::platform::openUdp();
    ASSERT_FALSE(camel::platform::bindTo(searched, {camel::platform::kLoopbackAddress, 0}));
    options.searchPort = camel::platform::boundTo(searched)->port;
    options.searchInterval = 60s;
    PlayerFinder rare(options, {});
    char buffer[2048];
    while (!camel::platform::pollReadable({searched}, 500ms).empty())
        camel::platform::receiveSome(searched, buffer, sizeof(buffer));
    up = true;
    EXPECT_FALSE(camel::platform::pollReadable({searched}, 3s).empty());
    camel::platform::closeSocket(searched);
}

TEST(PlayerFinderTest, APlayerThatOnlyStoppedAnsweringSearchesStays) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    PlayerFinder finder(optionsFor(renderer, 30ms), {});
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    renderer.goQuiet();
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(finder.players().size(), 1U);
}

TEST(PlayerFinderTest, APlayerThatComesBackAtANewAddressIsTheSamePlayer) {
    auto first = std::make_unique<FakeRenderer>(RendererKind::UpnpAv);
    FakeRenderer quiet(RendererKind::UpnpAv, "uuid:other");
    FinderOptions options = optionsFor(*first, 60s);
    PlayerFinder finder(options, {});
    ASSERT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
    const auto before = finder.players().front();
    first.reset();

    FakeRenderer moved(RendererKind::UpnpAv);
    moved.goQuiet();
    moved.announce(finder.notifyPort(), "ssdp:alive");
    ASSERT_TRUE(waitFor([&] { return finder.players().front().location == moved.location(); }));
    ASSERT_EQ(finder.players().size(), 1U);
    EXPECT_EQ(finder.players().front().description.udn, before.description.udn);
    EXPECT_NE(moved.location(), before.location);
}

// A player that came back at many addresses keeps only its last few: once silent it is asked at those, then forgotten.
TEST(PlayerFinderTest, OnlyAPlayersLastAddressesAreKept) {
    std::vector<std::unique_ptr<FakeRenderer>> addresses;
    for (int i = 0; i < 6; ++i) {
        addresses.push_back(std::make_unique<FakeRenderer>(RendererKind::UpnpAv, "uuid:moving"));
        addresses.back()->goQuiet();
    }
    PlayerFinder finder(optionsFor(*addresses.front(), 100ms), {});
    for (const auto& at : addresses) {
        const auto asked = at->requests().size();
        at->announce(finder.notifyPort(), "ssdp:alive");
        ASSERT_TRUE(waitFor([&] { return at->requests().size() > asked; }));
    }
    ASSERT_TRUE(waitFor(
        [&] { return finder.players().size() == 1 && finder.players().front().location == addresses.back()->location(); }));
    const auto oldestAsked = addresses.front()->requests().size();
    for (size_t i = 1; i < addresses.size(); ++i) addresses[i]->disappear();
    // Windows takes some 2 s to give up a connection to a port that is closed.
    EXPECT_TRUE(waitFor([&] { return finder.players().empty(); }, 15s));
    EXPECT_EQ(addresses.front()->requests().size(), oldestAsked);
}

TEST(PlayerFinderTest, ADescriptionWithAnotherUdnIsNotBelieved) {
    FakeRenderer renderer(RendererKind::UpnpAv, "uuid:real");
    renderer.goQuiet();
    PlayerFinder finder(optionsFor(renderer, 60s), {});
    const camel::platform::Socket out = camel::platform::openUdp();
    const std::string text = "NOTIFY * HTTP/1.1\r\nNT: urn:schemas-upnp-org:device:MediaRenderer:1\r\nNTS: ssdp:alive\r\nUSN: "
                             "uuid:forged::x\r\nLOCATION: " +
                             renderer.location() + "\r\n\r\n";
    camel::platform::sendTo(out, text, {camel::platform::kLoopbackAddress, finder.notifyPort()});
    camel::platform::closeSocket(out);
    ASSERT_TRUE(waitFor([&] { return !renderer.requests().empty(); }));
    std::this_thread::sleep_for(100ms);
    EXPECT_TRUE(finder.players().empty());
}

// A description that serves two devices, a root MediaRenderer and an embedded OpenHome one, is announced under each
// UDN: the root's answer, first, does not hide the device the description is for.
TEST(PlayerFinderTest, AnAnswerUnderAnotherUdnOfTheSameDescriptionDoesNotHideIt) {
    FakeRenderer renderer(RendererKind::OpenHome, "uuid:embedded");
    renderer.goQuiet();
    PlayerFinder finder(optionsFor(renderer, 60s), {});
    const auto notify = [&](const std::string& udn) {
        const camel::platform::Socket out = camel::platform::openUdp();
        const std::string text = "NOTIFY * HTTP/1.1\r\nNT: urn:schemas-upnp-org:device:MediaRenderer:1\r\nNTS: "
                                 "ssdp:alive\r\nUSN: " +
                                 udn + "::x\r\nLOCATION: " + renderer.location() + "\r\n\r\n";
        camel::platform::sendTo(out, text, {camel::platform::kLoopbackAddress, finder.notifyPort()});
        camel::platform::closeSocket(out);
    };
    notify("uuid:root");
    ASSERT_TRUE(waitFor([&] { return !renderer.requests().empty(); }));
    std::this_thread::sleep_for(100ms);
    ASSERT_TRUE(finder.players().empty());
    notify("uuid:embedded");
    EXPECT_TRUE(waitFor([&] { return finder.players().size() == 1; }));
}

TEST(PlayerLinkTest, SubscribesAndEndsItsSubscriptionWhenClosed) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    {
        auto events = std::make_shared<Events>();
        PlayerLink link(describe(renderer), into(events), kQuick);
        EXPECT_EQ(renderer.subscribers(), 1U);
    }
    EXPECT_EQ(renderer.subscribers(), 0U);
}

TEST(PlayerLinkTest, RefusedByAPlayerThatDoesNotAnswer) {
    auto description = [] {
        FakeRenderer renderer(RendererKind::UpnpAv);
        return describe(renderer);
    }();
    auto events = std::make_shared<Events>();
    EXPECT_THROW(PlayerLink(description, into(events), kQuick), std::runtime_error);
}

TEST(PlayerLinkTest, FollowsThePlayersOwnPauseAndPlayThroughEvents) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    renderer.set("state", "PLAYING");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "http://camel/b", ""});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::Paused));
}

// An event sent with chunked transfer encoding is read whole, not cut at what came with its headers.
TEST(PlayerLinkTest, FollowsAnEventSentInChunks) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    renderer.set("state", "PLAYING");
    renderer.chunkEvents(true);
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "http://camel/b", ""});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::Paused));
}

// A NOTIFY with the subscription's SID from another host on the network is not taken for the player's own.
#if defined(_WIN32)
TEST(PlayerLinkTest, AnEventFromAnotherHostIsNotTaken) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    renderer.set("state", "PLAYING");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "http://camel/b", ""});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    renderer.sendEventsFrom("127.0.0.2");
    renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    std::this_thread::sleep_for(500ms);
    EXPECT_FALSE(events->saw(PlayerEventKind::Paused));
    renderer.sendEventsFrom({});
    renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::Paused));
}
#endif

TEST(PlayerLinkTest, FollowsASeekFromThePlayersRemoteThroughThePoll) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    renderer.set("state", "PLAYING");
    renderer.set("time", "0:00:10");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), kQuick);
    link.expect({"http://camel/a", "", ""});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    std::this_thread::sleep_for(150ms);
    renderer.set("time", "0:02:00");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Seeked));
    EXPECT_EQ(events->find(PlayerEventKind::Seeked)->positionMs, 120000U);
}

TEST(PlayerLinkTest, FollowsNextAndPreviousFromThePlayersRemote) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "http://camel/b", "http://camel/z"});
    renderer.emitLastChange(R"(<CurrentTrackURI val="http://camel/b"/>)");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::NextTrack));
    std::this_thread::sleep_for(3100ms); // a report of the track just left means nothing while the change settles
    renderer.emitLastChange(R"(<CurrentTrackURI val="http://camel/a"/>)");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::PreviousTrack));
}

TEST(PlayerLinkTest, AnotherSourceTakingAUpnpPlayerOverEndsTheLink) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "", ""});
    renderer.emitLastChange(R"(<CurrentTrackURI val="http://other-app/song"/><TransportState val="PLAYING"/>)");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::TakenOver));
    renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    std::this_thread::sleep_for(100ms);
    EXPECT_FALSE(events->saw(PlayerEventKind::Paused));
}

TEST(PlayerLinkTest, APlayerThatDisappearsIsReportedLostOnce) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), kQuick);
    link.expect({"http://camel/a", "", ""});
    renderer.disappear();
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Lost));
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(events->count(PlayerEventKind::Lost), 1U);
}

TEST(PlayerLinkTest, RenewsSubscriptionsBeforeTheyRunOut) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.grantTimeout("Second-2");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), kQuick);
    const auto subscribes = [&] {
        const auto requests = renderer.requests();
        return std::ranges::count(requests, std::string("SUBSCRIBE /evt/AVTransport"));
    };
    EXPECT_TRUE(waitFor([&] { return subscribes() >= 2; }, 4s));
}

// A player that refuses to renew a subscription still plays and answers polls: the link goes on, asking again later.
TEST(PlayerLinkTest, ARefusedRenewalDoesNotLoseAPlayerThatAnswers) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.grantTimeout("Second-2");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), kQuick);
    renderer.refuseSubscriptions("AVTransport");
    std::this_thread::sleep_for(3s); // past the renewal, due after 1 s
    EXPECT_FALSE(events->saw(PlayerEventKind::Lost));
    EXPECT_FALSE(link.lost());
    const auto requests = renderer.requests();
    EXPECT_LE(std::ranges::count(requests, std::string("SUBSCRIBE /evt/AVTransport")), 3);
}

// A subscription granted without end (UPnP 1.0 allows it), or for longer than an int holds, is renewed as one granted
// for what was asked, not every second.
TEST(PlayerLinkTest, ASubscriptionGrantedWithoutEndIsNotRenewedEverySecond) {
    for (const std::string granted : {"Second-infinite", "Second-2147483648"}) {
        FakeRenderer renderer(RendererKind::UpnpAv);
        renderer.grantTimeout(granted);
        auto events = std::make_shared<Events>();
        PlayerLink link(describe(renderer), into(events), kQuick);
        std::this_thread::sleep_for(3s);
        const auto requests = renderer.requests();
        EXPECT_EQ(std::ranges::count(requests, std::string("SUBSCRIBE /evt/AVTransport")), 1) << granted;
    }
}

// A link that cannot subscribe to every service it needs ends the subscriptions it already made, rather than leave
// them on the player, sending to a closed port, for each try until the player's limit of subscribers.
TEST(PlayerLinkTest, ASubscriptionRefusedEndsThoseAlreadyMade) {
    FakeRenderer renderer(RendererKind::OpenHome);
    renderer.refuseSubscriptions("Time");
    auto events = std::make_shared<Events>();
    EXPECT_ANY_THROW({ const PlayerLink link(describe(renderer), into(events), kQuick); });
    EXPECT_EQ(renderer.subscribers(), 0U);
}

TEST(PlayerLinkTest, SubscribesAgainWhenThePlayerForgotAfterARestart) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.grantTimeout("Second-2");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), kQuick);
    renderer.forgetSubscriptions();
    EXPECT_EQ(renderer.subscribers(), 0U);
    EXPECT_TRUE(waitFor([&] { return renderer.subscribers() == 1; }, 4s));
    EXPECT_FALSE(events->saw(PlayerEventKind::Lost));
}

TEST(PlayerLinkTest, CommandsReachTheTransport) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    EXPECT_TRUE(link.play());
    EXPECT_TRUE(link.pause());
    EXPECT_TRUE(link.stop());
    const auto actions = renderer.actions();
    for (const char* action : {"Play", "Pause", "Stop"}) EXPECT_NE(std::ranges::find(actions, action), actions.end()) << action;
    renderer.refuseSoap(true);
    EXPECT_FALSE(link.play());
}

TEST(PlayerLinkTest, FollowsAnOpenHomePlayer) {
    FakeRenderer renderer(RendererKind::OpenHome);
    renderer.set("track", "7");
    renderer.set("state", "Playing");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    EXPECT_EQ(renderer.subscribers(), 3U);
    link.expect({"7", "8", "6"});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    renderer.emitVariable("Playlist", "TransportState", "Paused");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Paused));
    renderer.emitVariable("Playlist", "Id", "8");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::NextTrack));
    std::this_thread::sleep_for(3100ms); // a report of the track just left means nothing while the change settles
    renderer.emitVariable("Playlist", "Id", "7");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::PreviousTrack));
    renderer.emitVariable("Time", "Seconds", "10");
    renderer.emitVariable("Time", "Seconds", "200");
    renderer.emitVariable("Time", "Seconds", "201");
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Seeked));
    EXPECT_EQ(events->find(PlayerEventKind::Seeked)->positionMs, 201000U);
}

// A connection reset before it is read, as a port probe's, leaves the player's events coming.
TEST(PlayerLinkTest, AConnectionResetBeforeItIsReadLeavesEventsComing) {
    FakeRenderer renderer(RendererKind::OpenHome);
    renderer.set("track", "7");
    renderer.set("state", "Playing");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    ASSERT_TRUE(waitFor([&] { return renderer.subscribers() == 3; }));
    link.expect({"7", "8", "6"});
    ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
    for (int i = 0; i < 20; ++i) FakeRenderer::resetConnectionTo(renderer.callback("Playlist"));
    renderer.emitVariable("Playlist", "TransportState", "Paused");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::Paused));
}

TEST(PlayerLinkTest, ASourceChangeOnAnOpenHomePlayerIsATakeover) {
    FakeRenderer renderer(RendererKind::OpenHome);
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    renderer.emitVariable("Product", "SourceIndex", "1");
    ASSERT_TRUE(waitFor([&] { return renderer.subscribers() == 3; }));
    std::this_thread::sleep_for(100ms);
    link.expect({"7", "", ""});
    renderer.emitVariable("Product", "SourceIndex", "3");
    EXPECT_TRUE(events->waitFor(PlayerEventKind::TakenOver));
}

TEST(PlayerLinkTest, AForgedEventIsIgnored) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.set("track", "http://camel/a");
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    link.expect({"http://camel/a", "", ""});
    FakeRenderer stranger(RendererKind::UpnpAv);
    stranger.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)");
    std::this_thread::sleep_for(100ms);
    EXPECT_FALSE(events->saw(PlayerEventKind::Paused));
}

// Reads what the players on this network offer and what they are doing, and sends them nothing else.
TEST(NetworkPlayerHardwareTest, DISABLED_ReadsThePlayersOnThisNetwork) {
    PlayerFinder finder(FinderOptions{"239.255.255.250", 1900, 0}, {});
    std::this_thread::sleep_for(6s);
    const auto players = finder.players();
    ASSERT_FALSE(players.empty());
    for (const auto& player : players) {
        const auto& d = player.description;
        printf("%s (%s %s) %s %s\n", d.name.c_str(), d.manufacturer.c_str(), d.model.c_str(), d.udn.c_str(),
               d.protocol == PlayerProtocol::OpenHome ? "OpenHome" : "UPnP AV");
        for (const auto& service : d.services) printf("  %s\n", service.type.c_str());
        auto events = std::make_shared<Events>();
        PlayerLink link(d, into(events), {100ms, 2, 300, 2000});
        std::this_thread::sleep_for(1s);
        EXPECT_FALSE(events->saw(PlayerEventKind::Lost)) << d.name;
        printf("  playing=%d paused=%d\n", int(events->saw(PlayerEventKind::Playing)), int(events->saw(PlayerEventKind::Paused)));
    }
}

// Each player's first event after a subscription is taken, so its NOTIFY comes from the address of its event URLs.
// Only subscribes: nothing plays.
TEST(NetworkPlayerHardwareTest, DISABLED_TakesEachPlayersOwnEvents) {
    PlayerFinder finder(FinderOptions{"239.255.255.250", 1900, 0}, {});
    std::this_thread::sleep_for(6s);
    const auto players = finder.players();
    ASSERT_FALSE(players.empty());
    for (const auto& player : players) {
        const auto& d = player.description;
        PlayerEvents events(d, {"AVTransport", "RenderingControl"}, {2000ms, 2, 300, 3000});
        std::deque<PlayerEvents::Notification> taken;
        EXPECT_TRUE(waitFor([&] {
            auto more = events.take();
            taken.insert(taken.end(), more.begin(), more.end());
            return !taken.empty();
        })) << d.name;
        printf("%s: %zu events, first from %s\n", d.name.c_str(), taken.size(), taken.empty() ? "-" : taken.front().kind.c_str());
    }
}

// A player whose volume runs over another range than 0 to 100, as its description declares, is read and set on that scale.
TEST(PlayerVolumeTest, APlayersOwnVolumeRangeIsFollowed) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.volumeRange(0, 50);
    renderer.setVolume(25, false);
    PlayerVolume volume(describe(renderer), kQuick);
    ASSERT_TRUE(waitFor([&] { return volume.current().has_value(); }));
    EXPECT_EQ(volume.current()->level, 50U);
    volume.setLevel(100);
    EXPECT_TRUE(waitFor([&] { return renderer.volume() == "50"; }));
}

// A player found at another address whose MAC address the lookup finds none for this time keeps the one found before
// (CR3-R05-04).
TEST(PlayerFinderTest, AMacAddressFoundOnceIsNotErasedByALookupThatFindsNone) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    renderer.answerAlsoFrom(renderer.location() + "?second");
    auto options = optionsFor(renderer, 30ms);
    std::atomic<int> lookups = 0;
    options.macOf = [&](const std::string&) { return ++lookups == 1 ? std::string("aa:bb:cc:00:00:01") : std::string(); };
    PlayerFinder finder(options, {});
    ASSERT_TRUE(waitFor([&] { return lookups >= 2; })) << "both addresses looked up";
    std::this_thread::sleep_for(200ms);
    ASSERT_EQ(finder.players().size(), 1U);
    EXPECT_EQ(finder.players().front().mac, "aa:bb:cc:00:00:01");
}

TEST(PlayerFinderTest, ADeviceSendingItsDescriptionAByteAtATimeDoesNotHoldTheFinder) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    std::atomic<bool> asked = false;
    OneAnswer slow([&](camel::platform::Socket client, const std::stop_token& stop) {
        asked = true;
        camel::platform::sendSome(client, "HTTP/1.1 200 OK\r\nContent-Length: 100000\r\nConnection: close\r\n\r\n");
        for (int i = 0; i < 60 && !stop.stop_requested() && camel::platform::sendSome(client, "<") > 0; ++i)
            std::this_thread::sleep_for(500ms);
    });
    renderer.answerAlsoFrom(slow.url());
    auto finder = std::make_unique<PlayerFinder>(optionsFor(renderer), nullptr);
    ASSERT_TRUE(waitFor([&] { return asked.load(); }));
    const auto start = std::chrono::steady_clock::now();
    finder.reset();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 15s);
}

TEST(PlayerLinkTest, AChunkSizeThatOverflowsIsRefused) {
    FakeRenderer renderer(RendererKind::UpnpAv);
    auto events = std::make_shared<Events>();
    PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
    ASSERT_TRUE(waitFor([&] { return !renderer.callback("AVTransport").empty(); }));
    for (const std::string size : {"FFFFFFFFFFFFFFFE", "FFFFFFFFFFFFFFFF"}) {
        const auto socket = connectedTo(renderer.callback("AVTransport"));
        camel::platform::sendSome(socket,
                                  "NOTIFY /event HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n" + size + "\r\n0\r\n\r\n");
        camel::platform::endSending(socket);
        std::string reply;
        char buffer[256];
        for (int read = 0; (read = camel::platform::receiveSome(socket, buffer, sizeof buffer)) > 0;)
            reply.append(buffer, size_t(read));
        camel::platform::closeSocket(socket);
        EXPECT_TRUE(reply.starts_with("HTTP/1.1 412")) << size << ": " << reply;
    }
}

TEST(PlayerLinkTest, ASlowConnectionDoesNotHoldThePlayersEvents) {
#if defined(_WIN32)
    const std::vector<std::string> senders{"127.0.0.2", "127.0.0.1"};
#else
    const std::vector<std::string> senders{"127.0.0.1"};
#endif
    for (const auto& sender : senders) {
        FakeRenderer renderer(RendererKind::UpnpAv);
        renderer.set("track", "http://camel/a");
        renderer.set("state", "PLAYING");
        auto events = std::make_shared<Events>();
        PlayerLink link(describe(renderer), into(events), {60s, 2, 1800, 500});
        link.expect({"http://camel/a", "http://camel/b", ""});
        ASSERT_TRUE(events->waitFor(PlayerEventKind::Playing));
        const SlowSender slow(renderer.callback("AVTransport"),
                              camel::platform::ipv4FromText(sender).value_or(camel::platform::kLoopbackAddress));
        std::this_thread::sleep_for(100ms);
        std::jthread emitting([&] { renderer.emitLastChange(R"(<TransportState val="PAUSED_PLAYBACK"/>)"); });
        EXPECT_TRUE(waitFor([&] { return events->saw(PlayerEventKind::Paused); }, 8s)) << sender;
    }
}
