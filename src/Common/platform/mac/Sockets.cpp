// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/Sockets.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <SystemConfiguration/SystemConfiguration.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

namespace camel::platform {

static_assert(sizeof(HostAddress::bytes) >= sizeof(sockaddr_storage));

namespace {

int fdOf(Socket socket) {
    return int(socket);
}

Socket socketOf(int fd) {
    return fd < 0 ? kNoSocket : Socket(fd);
}

sockaddr_in nativeOf(Endpoint endpoint) {
    sockaddr_in native{};
    native.sin_len = sizeof(native);
    native.sin_family = AF_INET;
    native.sin_port = htons(endpoint.port);
    native.sin_addr.s_addr = htonl(endpoint.address.bits);
    return native;
}

Endpoint endpointOf(const sockaddr_in& native) {
    return {{ntohl(native.sin_addr.s_addr)}, ntohs(native.sin_port)};
}

template <class Value> bool setOption(Socket socket, int level, int option, const Value& value) {
    return setsockopt(fdOf(socket), level, option, &value, socklen_t(sizeof(value))) == 0;
}

Socket withoutSigpipe(int fd) {
    const Socket socket = socketOf(fd);
    if (socket != kNoSocket) setOption(socket, SOL_SOCKET, SO_NOSIGPIPE, 1);
    return socket;
}

int pollFor(Socket socket, short events, std::chrono::microseconds limit) {
    pollfd one{fdOf(socket), events, 0};
    return poll(&one, 1, int(std::chrono::ceil<std::chrono::milliseconds>(limit).count()));
}

timeval timevalOf(std::chrono::milliseconds time) {
    return {time_t(time.count() / 1000), suseconds_t(time.count() % 1000 * 1000)};
}

Reach connectNative(Socket socket, const sockaddr* peer, socklen_t size, std::chrono::milliseconds timeout) {
    setBlocking(socket, false);
    if (connect(fdOf(socket), peer, size) != 0) {
        if (errno == ECONNREFUSED) return Reach::Refused;
        if (errno != EINPROGRESS) return Reach::Failed;
    }
    const int ready = pollFor(socket, POLLOUT, timeout);
    if (ready == 0) return Reach::TimedOut;
    if (ready < 0) return Reach::Failed;
    int error = 0;
    socklen_t errorSize = sizeof(error);
    getsockopt(fdOf(socket), SOL_SOCKET, SO_ERROR, &error, &errorSize);
    return error == 0 ? Reach::Connected : Reach::Refused;
}

ip_mreq membershipOf(Ipv4 group, Ipv4 local) {
    ip_mreq membership{};
    membership.imr_multiaddr.s_addr = htonl(group.bits);
    membership.imr_interface.s_addr = htonl(local.bits);
    return membership;
}

// close() can hang when it meets a thread just entering accept() on the same socket: the kernel may lose the wake-up, and
// both wait forever. So closeSocket() first wakes the threads waiting here for a connection, and waits until they left.
// It closes under the lock, so that none enters in between.
struct Accepting {
    int listener;
    int wake;
};
std::mutex acceptingMutex;
std::condition_variable acceptingEnded;
std::vector<Accepting> accepting;
std::set<int> listeners;

bool listenOn(int socket, int connectionsWaiting) {
    std::scoped_lock lock(acceptingMutex);
    if (listen(socket, connectionsWaiting) != 0) return false;
    listeners.insert(socket);
    return true;
}

void closeOnceNoneAccepts(int socket) {
    const auto onListener = [&](const Accepting& each) { return each.listener == socket; };
    std::unique_lock lock(acceptingMutex);
    for (const Accepting& each : accepting)
        if (onListener(each)) write(each.wake, "", 1);
    acceptingEnded.wait(lock, [&] { return std::ranges::none_of(accepting, onListener); });
    listeners.erase(socket);
    close(socket);
}

// False once the listener is being closed.
bool waitForConnection(int listener) {
    int wake[2];
    {
        std::scoped_lock lock(acceptingMutex);
        // One closed already may have left its number to the pipe, or to another file.
        if (!listeners.contains(listener)) return false;
        if (pipe(wake) != 0) return true;
        accepting.push_back({listener, wake[1]});
    }
    for (const int end : wake) fcntl(end, F_SETFD, FD_CLOEXEC);
    pollfd either[]{{listener, POLLIN, 0}, {wake[0], POLLIN, 0}};
    while (poll(either, 2, -1) < 0 && errno == EINTR) {
    }
    {
        std::scoped_lock lock(acceptingMutex);
        std::erase_if(accepting, [&](const Accepting& each) { return each.wake == wake[1]; });
    }
    acceptingEnded.notify_all();
    close(wake[0]);
    close(wake[1]);
    return either[1].revents == 0;
}

} // namespace

SocketsInUse::SocketsInUse() = default;

SocketsInUse::~SocketsInUse() = default;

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
    return withoutSigpipe(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
}

Socket openTcpFor(const HostAddress& address) {
    return withoutSigpipe(
        ::socket(reinterpret_cast<const sockaddr_storage*>(address.bytes.data())->ss_family, SOCK_STREAM, IPPROTO_TCP));
}

Socket openUdp() {
    return withoutSigpipe(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
}

void closeSocket(Socket socket) {
    closeOnceNoneAccepts(fdOf(socket));
}

std::optional<SystemError> bindTo(Socket socket, Endpoint local) {
    const sockaddr_in native = nativeOf(local);
    if (bind(fdOf(socket), reinterpret_cast<const sockaddr*>(&native), sizeof(native)) == 0) return std::nullopt;
    return SystemError(errno);
}

std::optional<Endpoint> boundTo(Socket socket) {
    sockaddr_in native{};
    socklen_t size = sizeof(native);
    if (getsockname(fdOf(socket), reinterpret_cast<sockaddr*>(&native), &size) != 0) return std::nullopt;
    return endpointOf(native);
}

bool listenAt(Socket socket, int connectionsWaiting) {
    return listenOn(fdOf(socket), connectionsWaiting);
}

bool listenForMany(Socket socket) {
    return listenOn(fdOf(socket), SOMAXCONN);
}

Socket acceptFrom(Socket listener, Endpoint* peer) {
    if (!waitForConnection(fdOf(listener))) return kNoSocket;
    sockaddr_in native{};
    socklen_t size = sizeof(native);
    const Socket accepted = withoutSigpipe(accept(fdOf(listener), reinterpret_cast<sockaddr*>(&native), &size));
    if (peer) *peer = endpointOf(native);
    return accepted;
}

Reach connectWithin(Socket socket, Endpoint peer, std::chrono::milliseconds timeout) {
    const sockaddr_in native = nativeOf(peer);
    return connectNative(socket, reinterpret_cast<const sockaddr*>(&native), sizeof(native), timeout);
}

Reach connectWithin(Socket socket, const HostAddress& peer, std::chrono::milliseconds timeout) {
    return connectNative(socket, reinterpret_cast<const sockaddr*>(peer.bytes.data()), socklen_t(peer.size), timeout);
}

int sendSome(Socket socket, std::string_view data) {
    return int(send(fdOf(socket), data.data(), data.size(), 0));
}

bool sendAllWithoutBlocking(Socket socket, std::string_view data, std::chrono::milliseconds longestWait) {
    while (!data.empty()) {
        const int sent = sendSome(socket, data);
        if (sent > 0) {
            data.remove_prefix(size_t(sent));
            continue;
        }
        if ((errno != EAGAIN && errno != EWOULDBLOCK) || pollFor(socket, POLLOUT, longestWait) <= 0) return false;
    }
    return true;
}

int receiveSome(Socket socket, char* buffer, size_t size) {
    return int(recv(fdOf(socket), buffer, size, 0));
}

bool lastReceiveTimedOut() {
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

void sendTo(Socket socket, std::string_view datagram, Endpoint peer) {
    const sockaddr_in native = nativeOf(peer);
    sendto(fdOf(socket), datagram.data(), datagram.size(), 0, reinterpret_cast<const sockaddr*>(&native), sizeof(native));
}

int receiveFrom(Socket socket, char* buffer, size_t size, Endpoint& peer) {
    sockaddr_in native{};
    socklen_t nativeSize = sizeof(native);
    const auto received = recvfrom(fdOf(socket), buffer, size, 0, reinterpret_cast<sockaddr*>(&native), &nativeSize);
    peer = endpointOf(native);
    return int(received);
}

void endSending(Socket socket) {
    shutdown(fdOf(socket), SHUT_WR);
}

void endBothWays(Socket socket) {
    shutdown(fdOf(socket), SHUT_RDWR);
}

bool readableWithin(Socket socket, std::chrono::microseconds limit) {
    return pollFor(socket, POLLIN, limit) > 0;
}

bool closedByPeer(Socket socket) {
    char next = 0;
    return readableWithin(socket, std::chrono::microseconds::zero()) && recv(fdOf(socket), &next, 1, MSG_PEEK) <= 0;
}

std::vector<Socket> pollReadable(std::initializer_list<Socket> sockets, std::chrono::microseconds limit) {
    std::vector<pollfd> watched;
    for (const Socket socket : sockets) watched.push_back({fdOf(socket), POLLIN, 0});
    const int ready =
        poll(watched.data(), nfds_t(watched.size()), int(std::chrono::ceil<std::chrono::milliseconds>(limit).count()));
    if (ready < 0) std::this_thread::sleep_for(limit);
    std::vector<Socket> found;
    if (ready <= 0) return found;
    for (const pollfd& each : watched)
        if (each.fd >= 0 && each.revents != 0) found.push_back(Socket(each.fd));
    return found;
}

void setBlocking(Socket socket, bool blocking) {
    const int flags = fcntl(fdOf(socket), F_GETFL);
    fcntl(fdOf(socket), F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
}

void setReceiveTimeout(Socket socket, std::chrono::milliseconds timeout) {
    setOption(socket, SOL_SOCKET, SO_RCVTIMEO, timevalOf(timeout));
}

void setSendTimeout(Socket socket, std::chrono::milliseconds timeout) {
    setOption(socket, SOL_SOCKET, SO_SNDTIMEO, timevalOf(timeout));
}

void sendWithoutDelay(Socket socket) {
    setOption(socket, IPPROTO_TCP, TCP_NODELAY, 1);
}

void keepAlive(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_KEEPALIVE, 1);
}

void sharePort(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_REUSEADDR, 1);
    setOption(socket, SOL_SOCKET, SO_REUSEPORT, 1);
}

// macOS has no SO_EXCLUSIVEADDRUSE; with SO_REUSEPORT left unset, other users cannot bind the port, though this user's
// processes still can bind it on a more specific address. SO_REUSEADDR binds it again while the connections of the
// listener before wait in TIME_WAIT, as Windows does.
void claimPortAlone(Socket socket) {
    setOption(socket, SOL_SOCKET, SO_REUSEADDR, 1);
}

void setMulticastHops(Socket socket, uint8_t hops) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_TTL, hops);
}

void hearOwnMulticast(Socket socket) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_LOOP, uint8_t{1});
}

void multicastThrough(Socket socket, Ipv4 local) {
    setOption(socket, IPPROTO_IP, IP_MULTICAST_IF, in_addr{htonl(local.bits)});
}

bool joinGroup(Socket socket, Ipv4 group, Ipv4 local) {
    return setOption(socket, IPPROTO_IP, IP_ADD_MEMBERSHIP, membershipOf(group, local));
}

void leaveGroup(Socket socket, Ipv4 group, Ipv4 local) {
    setOption(socket, IPPROTO_IP, IP_DROP_MEMBERSHIP, membershipOf(group, local));
}

// The Bonjour name ("Camels-MacBook"), steady across networks, unlike gethostname's DHCP-given one.
std::string hostName() {
    if (const CFStringRef local = SCDynamicStoreCopyLocalHostName(nullptr)) {
        char name[256] = {};
        const bool converted = CFStringGetCString(local, name, sizeof(name), kCFStringEncodingUTF8);
        CFRelease(local);
        if (converted && name[0]) return name;
    }
    char name[256] = {};
    gethostname(name, sizeof(name) - 1);
    return name;
}

std::vector<Ipv4> localAddresses() {
    std::vector<Ipv4> addresses;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return addresses;
    for (const ifaddrs* each = list; each; each = each->ifa_next) {
        if (!each->ifa_addr || each->ifa_addr->sa_family != AF_INET) continue;
        if ((each->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING) || (each->ifa_flags & IFF_LOOPBACK)) continue;
        addresses.push_back(endpointOf(*reinterpret_cast<const sockaddr_in*>(each->ifa_addr)).address);
    }
    freeifaddrs(list);
    return addresses;
}

std::optional<Ipv4> localAddressTowards(Ipv4 peer) {
    constexpr uint16_t kDiscardPort = 9;
    const Socket probe = openUdp();
    const sockaddr_in native = nativeOf({peer, kDiscardPort});
    std::optional<Endpoint> local;
    if (connect(fdOf(probe), reinterpret_cast<const sockaddr*>(&native), sizeof(native)) == 0) local = boundTo(probe);
    closeSocket(probe);
    if (!local) return std::nullopt;
    return local->address;
}

// The ARP table as it stands; unlike Windows' ResolveIpNetEntry2 no ARP request is sent for a missing entry. macOS shows
// other hosts' entries only to a process with local network access.
std::vector<uint8_t> hardwareAddressOf(Ipv4 neighbour) {
    int query[] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_LLINFO};
    size_t size = 0;
    if (sysctl(query, std::size(query), nullptr, &size, nullptr, 0) != 0) return {};
    std::vector<char> table(size);
    if (sysctl(query, std::size(query), table.data(), &size, nullptr, 0) != 0) return {};
    const auto rounded = [](size_t length) { return length ? 1 + ((length - 1) | (sizeof(uint32_t) - 1)) : sizeof(uint32_t); };
    for (size_t at = 0; at + sizeof(rt_msghdr) <= size;) {
        const auto* message = reinterpret_cast<const rt_msghdr*>(table.data() + at);
        if (message->rtm_msglen == 0) break;
        at += message->rtm_msglen;
        const auto* address = reinterpret_cast<const sockaddr_in*>(message + 1);
        if (ntohl(address->sin_addr.s_addr) != neighbour.bits) continue;
        const auto* link =
            reinterpret_cast<const sockaddr_dl*>(reinterpret_cast<const char*>(address) + rounded(address->sin_len));
        if (link->sdl_family != AF_LINK || link->sdl_alen == 0) continue;
        const auto* bytes = reinterpret_cast<const uint8_t*>(LLADDR(link));
        return {bytes, bytes + link->sdl_alen};
    }
    return {};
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
        std::memcpy(address.bytes.data(), each->ai_addr, std::min(address.bytes.size(), size_t(each->ai_addrlen)));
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
