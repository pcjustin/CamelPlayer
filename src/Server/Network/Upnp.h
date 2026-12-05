// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The messages of UPnP AV and OpenHome players (docs/Plan.md §5.10): SSDP, device descriptions, SOAP and GENA. Everything
// here comes from the network and is parsed with its size limited and without DTDs.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace camel::server::upnp {

inline constexpr size_t kMaxMessageBytes = size_t{1} << 20;

struct XmlNode {
    std::string name; // without its namespace prefix
    std::string text;
    std::map<std::string, std::string> attributes;
    std::vector<XmlNode> children;
    const XmlNode* child(std::string_view childName) const;
    std::string childText(std::string_view childName) const;
};
std::optional<XmlNode> parseXml(std::string_view xml);

enum class PlayerProtocol : uint8_t { UpnpAv, OpenHome };

struct PlayerService {
    std::string type, controlUrl, eventUrl, scpdUrl;
    bool operator==(const PlayerService&) const = default;
};

struct PlayerDescription {
    std::string udn, name, manufacturer, model;
    PlayerProtocol protocol = PlayerProtocol::UpnpAv;
    std::vector<PlayerService> services;
    const PlayerService* service(std::string_view kind) const; // "AVTransport", "Playlist", ...
    bool operator==(const PlayerDescription&) const = default;
};

// A player is told apart by what it offers: OpenHome when it has Product and Playlist, otherwise UPnP AV when it has
// AVTransport; nothing for anything else. Relative URLs resolve against `location`; an absolute one on another host is
// not used.
std::optional<PlayerDescription> parseDescription(std::string_view xml, const std::string& location);

enum class SsdpKind : uint8_t { Response, Alive, ByeBye };

struct SsdpMessage {
    SsdpKind kind = SsdpKind::Response;
    std::string udn, location;
    bool operator==(const SsdpMessage&) const = default;
};
// Nothing for messages about anything but a media renderer or an OpenHome product, or with a location `isLanUrl` refuses.
std::optional<SsdpMessage> parseSsdp(std::string_view text, bool loopback = false);
std::vector<std::string> searchRequests(const std::string& host, uint16_t port); // one M-SEARCH for each kind of player

// Only plain HTTP to an address on the local network, read as WinHTTP reads it and without a user name or password: a
// message on the network must not make CamelPlayer fetch anything else. This machine's own addresses only with `loopback`,
// for players looked for on this machine.
bool isLanUrl(const std::string& url, bool loopback = false);
std::string hostOf(const std::string& url);

std::string soapRequest(std::string_view serviceType, std::string_view action,
                        const std::vector<std::pair<std::string, std::string>>& arguments);

struct SoapReply {
    bool ok = false;
    std::map<std::string, std::string> values;
    int errorCode = 0; // the UPnP error of a fault
};
SoapReply parseSoapReply(unsigned status, std::string_view body);
// `action` on `service`, posted with its SOAP headers and its reply parsed. Throws when the player does not answer.
SoapReply call(const PlayerService& service, std::string_view action,
               const std::vector<std::pair<std::string, std::string>>& arguments, int timeoutMs);

// The variables of a GENA event, and those inside a LastChange value.
std::map<std::string, std::string> parsePropertySet(std::string_view xml);
std::map<std::string, std::string> parseLastChange(std::string_view xml);

// What a player's ConnectionManager declares it can play.
struct PlayerFormats {
    bool wav = false, l16 = false, l24 = false, dsf = false;
    bool operator==(const PlayerFormats&) const = default;
};
PlayerFormats parseProtocolInfo(std::string_view sink);
std::vector<std::string> parseActions(std::string_view scpd);
// The minimum and maximum a service description gives for `variable`, when it gives a range wider than one value.
std::optional<std::pair<int64_t, int64_t>> parseVariableRange(std::string_view scpd, std::string_view variable);

struct DidlTrack {
    std::string title, artist, album, coverUrl, protocolInfo, url;
    uint64_t durationMs = 0, sizeBytes = 0;
    // The format of the stream sent, after any conversion: DSD by its bit rate and 1 bit. 0 leaves an attribute out.
    uint32_t sampleFrequency = 0, bitsPerSample = 0, channels = 0;
};
std::string didlLite(const DidlTrack& track);

// Text made safe for an XML element or a quoted attribute.
std::string escape(std::string_view text);

// The address of this computer that `host` can reach.
std::string localAddressFor(const std::string& host);

// A TCP socket listening on the address of this computer that `player` reaches, and its "http://address:port". Throws
// NoRoute when no address reaches the player, std::runtime_error when the socket cannot be made, bound or listened on.
struct NoRoute : std::runtime_error {
    NoRoute() : std::runtime_error("no route to the player") {}
};
struct Listener {
    uintptr_t socket = 0; // a SOCKET
    std::string base;
};
Listener listenFor(const PlayerDescription& player);
// The same on this computer's address `local`.
Listener listenOn(const std::string& local);

std::optional<uint64_t> parseDuration(std::string_view text); // h:mm:ss[.fff] in milliseconds
std::string formatDuration(uint64_t milliseconds);

} // namespace camel::server::upnp
