// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "Common/platform/win/AdapterAddresses.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <iphlpapi.h>
#include <netioapi.h>

#pragma comment(lib, "iphlpapi.lib")

namespace camel::platform {

std::vector<Ipv4> adapterAddresses(unsigned long firstGuessOfBytes) {
    constexpr int kAttemptsAsAdaptersCome = 3;
    std::vector<Ipv4> addresses;
    ULONG size = firstGuessOfBytes;
    std::vector<char> buffer;
    IP_ADAPTER_ADDRESSES* list = nullptr;
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < kAttemptsAsAdaptersCome && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET, flags, nullptr, list, &size);
    }
    if (result != NO_ERROR) return addresses;
    for (auto* adapter = list; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next)
            addresses.push_back({ntohl(reinterpret_cast<sockaddr_in*>(unicast->Address.lpSockaddr)->sin_addr.s_addr)});
    }
    return addresses;
}

std::vector<Ipv4> localAddresses() {
    return adapterAddresses(16 * 1024);
}

std::vector<uint8_t> hardwareAddressOf(Ipv4 neighbour) {
    MIB_IPNET_ROW2 row{};
    row.Address.si_family = AF_INET;
    row.Address.Ipv4.sin_addr.s_addr = htonl(neighbour.bits);
    if (ResolveIpNetEntry2(&row, nullptr) != NO_ERROR) return {};
    return {row.PhysicalAddress, row.PhysicalAddress + row.PhysicalAddressLength};
}

} // namespace camel::platform
