#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace clinic {

struct Address {
    std::wstring address;
    std::uint32_t prefixLength = 0;
};

struct AdapterSnapshot {
    std::wstring id;
    std::wstring name;
    std::wstring description;
    std::wstring status;
    std::uint32_t type = 0;
    std::uint32_t index = 0;
    bool dhcpEnabled = false;
    std::vector<Address> ipv4;
    std::vector<Address> ipv6;
    std::vector<std::wstring> gateways;
    std::vector<std::wstring> dnsServers;
};

struct NetworkSnapshot {
    std::vector<AdapterSnapshot> adapters;
};

class NetworkMonitor {
public:
    NetworkMonitor() = default;

    bool Collect(NetworkSnapshot& snapshot,
                 std::wstring& error) const;
};

} // namespace clinic
