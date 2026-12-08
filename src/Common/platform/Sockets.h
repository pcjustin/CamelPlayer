// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Common/platform/SystemError.h"

namespace camel::platform {

using Socket = uintptr_t;
inline constexpr Socket kNoSocket = ~Socket{0};

class SocketsInUse {
public:
    SocketsInUse();
    ~SocketsInUse();
    SocketsInUse(const SocketsInUse&) = delete;
    SocketsInUse& operator=(const SocketsInUse&) = delete;
};

struct Ipv4 {
    uint32_t bits = 0;

    bool isLoopback() const { return bits >> 24 == 127; }
    bool isMulticast() const { return bits >> 28 == 0xE; }
    bool operator==(const Ipv4&) const = default;
};
inline constexpr Ipv4 kAnyAddress{0};
inline constexpr Ipv4 kLoopbackAddress{0x7F000001};

std::optional<Ipv4> ipv4FromText(const std::string& text);
std::string textOf(Ipv4 address);

struct Endpoint {
    Ipv4 address;
    uint16_t port = 0;

    bool operator==(const Endpoint&) const = default;
};

struct HostAddress {
    alignas(8) std::array<std::byte, 128> bytes{};
    int size = 0;
};

Socket openTcp();
Socket openTcpFor(const HostAddress& address);
Socket openUdp();
void closeSocket(Socket socket);

std::optional<SystemError> bindTo(Socket socket, Endpoint local);
std::optional<Endpoint> boundTo(Socket socket);
bool listenAt(Socket socket, int connectionsWaiting);
bool listenForMany(Socket socket);
Socket acceptFrom(Socket listener, Endpoint* peer = nullptr);

enum class Reach : uint8_t { Connected, Refused, TimedOut, Failed };
Reach connectWithin(Socket socket, Endpoint peer, std::chrono::milliseconds timeout);
Reach connectWithin(Socket socket, const HostAddress& peer, std::chrono::milliseconds timeout);

int sendSome(Socket socket, std::string_view data);
bool sendAllWithoutBlocking(Socket socket, std::string_view data, std::chrono::milliseconds longestWait);
int receiveSome(Socket socket, char* buffer, size_t size);
bool lastReceiveTimedOut();
void sendTo(Socket socket, std::string_view datagram, Endpoint peer);
int receiveFrom(Socket socket, char* buffer, size_t size, Endpoint& peer);
void endSending(Socket socket);
void endBothWays(Socket socket);

bool readableWithin(Socket socket, std::chrono::microseconds limit);
bool closedByPeer(Socket socket);
std::vector<Socket> pollReadable(std::initializer_list<Socket> sockets, std::chrono::microseconds limit);

void setBlocking(Socket socket, bool blocking);
void setReceiveTimeout(Socket socket, std::chrono::milliseconds timeout);
void setSendTimeout(Socket socket, std::chrono::milliseconds timeout);
void sendWithoutDelay(Socket socket);
void keepAlive(Socket socket);
void sharePort(Socket socket);
void claimPortAlone(Socket socket);

void setMulticastHops(Socket socket, uint8_t hops);
void hearOwnMulticast(Socket socket);
void multicastThrough(Socket socket, Ipv4 local);
bool joinGroup(Socket socket, Ipv4 group, Ipv4 local);
void leaveGroup(Socket socket, Ipv4 group, Ipv4 local);

std::string hostName();
std::vector<Ipv4> localAddresses();
std::optional<Ipv4> localAddressTowards(Ipv4 peer);
std::vector<uint8_t> hardwareAddressOf(Ipv4 neighbour);
std::vector<HostAddress> resolveForTcp(const std::string& host, uint16_t port);
std::optional<Ipv4> resolveIpv4(const std::string& host);

} // namespace camel::platform
