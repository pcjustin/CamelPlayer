// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Sockets.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace camel::platform {

static_assert(sizeof(Socket) == sizeof(SOCKET));
static_assert(sizeof(HostAddress::bytes) >= sizeof(sockaddr_storage));

namespace {

sockaddr_in nativeOf(Endpoint endpoint) {
    sockaddr_in native{};
    native.sin_family = AF_INET;
    native.sin_port = htons(endpoint.port);
    native.sin_addr.s_addr = htonl(endpoint.address.bits);
    return native;
}

Endpoint endpointOf(const sockaddr_in& native) {
    return {{ntohl(native.sin_addr.s_addr)}, ntohs(native.sin_port)};
}

template <class Value> bool setOption(Socket socket, int level, int option, const Value& value) {
    return setsockopt(socket, level, option, reinterpret_cast<const char*>(&value), int(sizeof(value))) == 0;
}

timeval timevalOf(std::chrono::microseconds time) {
    return {long(time.count() / 1'000'000), long(time.count() % 1'000'000)};
}

bool writableWithin(Socket socket, std::chrono::microseconds limit) {
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(socket, &writable);
    const timeval wait = timevalOf(limit);
    return select(0, nullptr, &writable, nullptr, &wait) > 0;
}

Reach connectNative(Socket socket, const sockaddr* peer, int size, std::chrono::milliseconds timeout) {
    setBlocking(socket, false);
    if (connect(socket, peer, size) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        if (error == WSAECONNREFUSED) return Reach::Refused;
        if (error != WSAEWOULDBLOCK) return Reach::Failed;
    }
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(socket, &writable);
    FD_SET(socket, &failed);
    const timeval wait = timevalOf(timeout);
    const int ready = select(0, nullptr, &writable, &failed, &wait);
    if (ready > 0 && FD_ISSET(socket, &writable) && !FD_ISSET(socket, &failed)) return Reach::Connected;
    if (ready > 0) return Reach::Refused;
    return ready == 0 ? Reach::TimedOut : Reach::Failed;
}

ip_mreq membershipOf(Ipv4 group, Ipv4 local) {
    ip_mreq membership{};
    membership.imr_multiaddr.s_addr = htonl(group.bits);
    membership.imr_interface.s_addr = htonl(local.bits);
    return membership;
}

} // namespace

SocketsInUse::SocketsInUse() {
    WSADATA details;
    WSAStartup(MAKEWORD(2, 2), &details);
}

SocketsInUse::~SocketsInUse() {
    WSACleanup();
}

std::optional<Ipv4> ipv4FromText(const std::string& text) {
    in_addr address{};
    if (inet_pton(AF_INET, text.c_str(), &address) != 1) return std::nullopt;
    return Ipv4{ntohl(address.s_addr)};
}

std::string textOf(Ipv4 address) {
    in_addr native{};
    native.s_addr = htonl(address.bits);
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &native, text, sizeof(text));
    return text;
}

Socket openTcp() {
    return ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
}

Socket openTcpFor(const HostAddress& address) {
    return ::socket(reinterpret_cast<const sockaddr_storage*>(address.bytes.data())->ss_family, SOCK_STREAM, IPPROTO_TCP);
}

Socket openUdp() {
    return ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
}

void closeSocket(Socket socket) {
    closesocket(socket);
}

std::optional<SystemError> bindTo(Socket socket, Endpoint local) {
    const sockaddr_in native = nativeOf(local);
    if (bind(socket, reinterpret_cast<const sockaddr*>(&native), sizeof(native)) == 0) return std::nullopt;
    return SystemError(WSAGetLastError());
}

std::optional<Endpoint> boundTo(Socket socket) {
    sockaddr_in native{};
    int size = sizeof(native);
    if (getsockname(socket, reinterpret_cast<sockaddr*>(&native), &size) != 0) return std::nullopt;
    return endpointOf(native);
}

bool listenAt(Socket socket, int connectionsWaiting) {
    return listen(socket, connectionsWaiting) == 0;
}

bool listenForMany(Socket socket) {
    return listen(socket, SOMAXCONN) == 0;
}

Socket acceptFrom(Socket listener, Endpoint* peer) {
    sockaddr_in native{};
    int size = sizeof(native);
    const Socket accepted = accept(listener, reinterpret_cast<sockaddr*>(&native), &size);
    if (peer) *peer = endpointOf(native);
    return accepted;
}

Reach connectWithin(Socket socket, Endpoint peer, std::chrono::milliseconds timeout) {
    const sockaddr_in native = nativeOf(peer);
    return connectNative(socket, reinterpret_cast<const sockaddr*>(&native), sizeof(native), timeout);
}

Reach connectWithin(Socket socket, const HostAddress& peer, std::chrono::milliseconds timeout) {
    return connectNative(socket, reinterpret_cast<const sockaddr*>(peer.bytes.data()), peer.size, timeout);
}

int sendSome(Socket socket, std::string_view data) {
    return send(socket, data.data(), int(data.size()), 0);
}

bool sendAllWithoutBlocking(Socket socket, std::string_view data, std::chrono::milliseconds longestWait) {
    while (!data.empty()) {
        const int sent = sendSome(socket, data);
        if (sent > 0) {
            data.remove_prefix(size_t(sent));
            continue;
        }
        if (WSAGetLastError() != WSAEWOULDBLOCK || !writableWithin(socket, longestWait)) return false;
    }
    return true;
}

int receiveSome(Socket socket, char* buffer, size_t size) {
    return recv(socket, buffer, int(size), 0);
}

bool lastReceiveTimedOut() {
    return WSAGetLastError() == WSAETIMEDOUT;
}

void sendTo(Socket socket, std::string_view datagram, Endpoint peer) {
    const sockaddr_in native = nativeOf(peer);
    sendto(socket, datagram.data(), int(datagram.size()), 0, reinterpret_cast<const sockaddr*>(&native), sizeof(native));
}

int receiveFrom(Socket socket, char* buffer, size_t size, Endpoint& peer) {
    sockaddr_in native{};
    int nativeSize = sizeof(native);
    const int received = recvfrom(socket, buffer, int(size), 0, reinterpret_cast<sockaddr*>(&native), &nativeSize);
    peer = endpointOf(native);
    return received;
}

void endSending(Socket socket) {
    shutdown(socket, SD_SEND);
}

void endBothWays(Socket socket) {
    shutdown(socket, SD_BOTH);
}

bool readableWithin(Socket socket, std::chrono::microseconds limit) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket, &readable);
    const timeval wait = timevalOf(limit);
    return select(0, &readable, nullptr, nullptr, &wait) > 0;
}

bool closedByPeer(Socket socket) {
    char next = 0;
    return readableWithin(socket, std::chrono::microseconds::zero()) && recv(socket, &next, 1, MSG_PEEK) <= 0;
}

std::vector<Socket> pollReadable(std::initializer_list<Socket> sockets, std::chrono::microseconds limit) {
    fd_set readable;
    FD_ZERO(&readable);
    for (const Socket socket : sockets)
        if (socket != kNoSocket) FD_SET(socket, &readable);
    const timeval wait = timevalOf(limit);
    const int ready = select(0, &readable, nullptr, nullptr, &wait);
    if (ready == SOCKET_ERROR) std::this_thread::sleep_for(limit);
    std::vector<Socket> found;
    if (ready <= 0) return found;
    std::ranges::copy_if(sockets, std::back_inserter(found), [&](Socket socket) { return FD_ISSET(socket, &readable) != 0; });
    return found;
}

void setBlocking(Socket socket, bool blocking) {
    u_long withoutBlocking = blocking ? 0 : 1;
    ioctlsocket(socket, FIONBIO, &withoutBlocking);
}

void setReceiveTimeout(Socket socket, std::chrono::milliseconds timeout) {
    setOption(socket, SOL_SOCKET, SO_RCVTIMEO, DWORD(timeout.count()));
}

void setSendTimeout(Socket socket, std::chrono::milliseconds timeout) {
    setOption(socket, SOL_SOCKET, SO_SNDTIMEO, DWORD(timeout.count()));
}

void sendWithoutDelay(Socket socket) {
    setOption(socket, IPPROTO_TCP, TCP_NODELAY, BOOL{TRUE});
}

void keepAlive(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_KEEPALIVE, BOOL{TRUE});
}

void sharePort(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_REUSEADDR, BOOL{TRUE});
}

void claimPortAlone(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, BOOL{TRUE});
}

void setMulticastHops(Socket socket, uint8_t hops) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_TTL, DWORD{hops});
}

void hearOwnMulticast(Socket socket) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_LOOP, DWORD{1});
}

void multicastThrough(Socket socket, Ipv4 local) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_IF, htonl(local.bits));
}

bool joinGroup(Socket socket, Ipv4 group, Ipv4 local) {
    return setOption(socket, IPPROTO_IP, IP_ADD_MEMBERSHIP, membershipOf(group, local));
}

void leaveGroup(Socket socket, Ipv4 group, Ipv4 local) {
    setOption(socket, IPPROTO_IP, IP_DROP_MEMBERSHIP, membershipOf(group, local));
}

std::string hostName() {
    char name[256] = {};
    gethostname(name, int(sizeof(name)) - 1);
    return name;
}

std::optional<Ipv4> localAddressTowards(Ipv4 peer) {
    constexpr uint16_t kDiscardPort = 9;
    const Socket probe = openUdp();
    const sockaddr_in native = nativeOf({peer, kDiscardPort});
    std::optional<Endpoint> local;
    if (connect(probe, reinterpret_cast<const sockaddr*>(&native), sizeof(native)) == 0) local = boundTo(probe);
    closeSocket(probe);
    if (!local) return std::nullopt;
    return local->address;
}

std::vector<HostAddress> resolveForTcp(const std::string& host, uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* found = nullptr;
    std::vector<HostAddress> addresses;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) return addresses;
    for (const addrinfo* each = found; each; each = each->ai_next) {
        HostAddress& address = addresses.emplace_back();
        std::memcpy(address.bytes.data(), each->ai_addr, std::min(address.bytes.size(), each->ai_addrlen));
        address.size = int(each->ai_addrlen);
    }
    freeaddrinfo(found);
    return addresses;
}

std::optional<Ipv4> resolveIpv4(const std::string& host) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) return std::nullopt;
    const Endpoint first = endpointOf(*reinterpret_cast<const sockaddr_in*>(found->ai_addr));
    freeaddrinfo(found);
    return first.address;
}

} // namespace camel::platform
