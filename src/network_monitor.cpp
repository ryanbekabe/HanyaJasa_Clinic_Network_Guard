#include "clinic/network_monitor.h"
#include "process_monitor.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objbase.h>
#include <iphlpapi.h>

#include <sstream>
#include <utility>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace {

std::wstring AddressToString(const SOCKADDR* address) {
    if (!address) {
        return {};
    }

    wchar_t buffer[INET6_ADDRSTRLEN]{};
    if (address->sa_family == AF_INET) {
        const auto* ipv4 =
            reinterpret_cast<const SOCKADDR_IN*>(address);
        if (InetNtopW(AF_INET,
                      const_cast<IN_ADDR*>(&ipv4->sin_addr),
                      buffer,
                      INET6_ADDRSTRLEN)) {
            return buffer;
        }
    } else if (address->sa_family == AF_INET6) {
        const auto* ipv6 =
            reinterpret_cast<const SOCKADDR_IN6*>(address);
        if (InetNtopW(AF_INET6,
                      const_cast<IN6_ADDR*>(&ipv6->sin6_addr),
                      buffer,
                      INET6_ADDRSTRLEN)) {
            return buffer;
        }
    }
    return {};
}

std::wstring StatusText(IF_OPER_STATUS status) {
    switch (status) {
    case IfOperStatusUp: return L"UP";
    case IfOperStatusDown: return L"DOWN";
    case IfOperStatusTesting: return L"TESTING";
    case IfOperStatusUnknown: return L"UNKNOWN";
    case IfOperStatusDormant: return L"DORMANT";
    case IfOperStatusNotPresent: return L"NOT_PRESENT";
    case IfOperStatusLowerLayerDown: return L"LOWER_LAYER_DOWN";
    default: return L"UNKNOWN";
    }
}

std::wstring GuidText(const GUID& guid) {
    wchar_t buffer[64]{};
    if (StringFromGUID2(guid, buffer, 64) > 0) {
        return buffer;
    }
    return L"";
}

} // namespace

namespace clinic {

bool NetworkMonitor::Collect(NetworkSnapshot& snapshot,
                             std::wstring& error,
                             bool includeProcessNetworkActivity,
                             bool includeProcessCommandLine) const {
    ULONG bufferSize = 15 * 1024;
    std::vector<unsigned char> buffer(bufferSize);
    DWORD result = NO_ERROR;

    for (int attempt = 0; attempt < 3; ++attempt) {
        result = GetAdaptersAddresses(
            AF_UNSPEC,
            GAA_FLAG_INCLUDE_GATEWAYS |
                GAA_FLAG_INCLUDE_PREFIX,
            nullptr,
            reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()),
            &bufferSize);
        if (result == ERROR_BUFFER_OVERFLOW) {
            buffer.resize(bufferSize);
            continue;
        }
        break;
    }

    if (result != NO_ERROR) {
        error = L"GetAdaptersAddresses failed with error " +
                std::to_wstring(result);
        return false;
    }

    snapshot = {};
    const auto* adapter =
        reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());

    while (adapter) {
        AdapterSnapshot item;
        item.id = GuidText(adapter->NetworkGuid);
        item.name = adapter->FriendlyName ? adapter->FriendlyName : L"";
        item.description =
            adapter->Description ? adapter->Description : L"";
        item.status = StatusText(adapter->OperStatus);
        item.type = adapter->IfType;
        item.index = adapter->IfIndex;
        item.dhcpEnabled = adapter->Dhcpv4Enabled != 0;

        for (auto* unicast = adapter->FirstUnicastAddress;
             unicast;
             unicast = unicast->Next) {
            const std::wstring address =
                AddressToString(unicast->Address.lpSockaddr);
            if (address.empty()) {
                continue;
            }

            Address entry;
            entry.address = address;
            entry.prefixLength = unicast->OnLinkPrefixLength;
            if (unicast->Address.lpSockaddr->sa_family == AF_INET) {
                item.ipv4.push_back(entry);
            } else if (unicast->Address.lpSockaddr->sa_family ==
                       AF_INET6) {
                item.ipv6.push_back(entry);
            }
        }

        for (auto* gateway = adapter->FirstGatewayAddress;
             gateway;
             gateway = gateway->Next) {
            const std::wstring address =
                AddressToString(gateway->Address.lpSockaddr);
            if (!address.empty()) {
                item.gateways.push_back(address);
            }
        }

        for (auto* dns = adapter->FirstDnsServerAddress;
             dns;
             dns = dns->Next) {
            const std::wstring address =
                AddressToString(dns->Address.lpSockaddr);
            if (!address.empty()) {
                item.dnsServers.push_back(address);
            }
        }

        snapshot.adapters.push_back(std::move(item));
        adapter = adapter->Next;
    }

    if (includeProcessNetworkActivity) {
        std::wstring processError;
        if (!CollectProcessNetworkActivity(
                snapshot.processNetworkActivity,
                includeProcessCommandLine, processError)) {
            snapshot.processActivityError = std::move(processError);
        }
    }

    return true;
}

} // namespace clinic
