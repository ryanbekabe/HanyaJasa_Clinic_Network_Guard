#include "process_monitor.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <winternl.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr ULONG kProcessCommandLineInformation = 60;
constexpr ULONG kMaxCommandLineBuffer = 1024u * 1024u;

using NtQueryInformationProcessFunction = NTSTATUS(NTAPI*)(
    HANDLE, ULONG, PVOID, ULONG, PULONG);

struct ProcessDetails {
    std::wstring name;
    std::wstring path;
    std::wstring commandLine;
};

std::wstring FormatEndpoint(const std::wstring& address,
                            DWORD networkOrderPort,
                            bool ipv6) {
    const std::wstring port = std::to_wstring(
        ntohs(static_cast<u_short>(networkOrderPort & 0xFFFFu)));
    if (ipv6) {
        return L"[" + address + L"]:" + port;
    }
    return address + L":" + port;
}

std::wstring FormatIpv4(DWORD address) {
    IN_ADDR value{};
    value.S_un.S_addr = address;
    wchar_t text[INET_ADDRSTRLEN]{};
    return InetNtopW(AF_INET, &value, text, INET_ADDRSTRLEN)
               ? text
               : L"unknown";
}

std::wstring FormatIpv6(const UCHAR address[16]) {
    IN6_ADDR value{};
    memcpy(&value, address, sizeof(value));
    wchar_t text[INET6_ADDRSTRLEN]{};
    return InetNtopW(AF_INET6, &value, text, INET6_ADDRSTRLEN)
               ? text
               : L"unknown";
}

bool ReadTcpTable(ULONG family,
                  std::vector<unsigned char>& buffer,
                  std::wstring& error) {
    ULONG size = 0;
    DWORD result = GetExtendedTcpTable(
        nullptr, &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER && result != NO_ERROR) {
        error = L"GetExtendedTcpTable size query failed: " +
                std::to_wstring(result);
        return false;
    }
    if (size == 0) {
        buffer.clear();
        return true;
    }

    buffer.resize(size);
    result = GetExtendedTcpTable(
        buffer.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != NO_ERROR) {
        error = L"GetExtendedTcpTable failed: " +
                std::to_wstring(result);
        return false;
    }
    buffer.resize(size);
    return true;
}

bool ReadUdpTable(ULONG family,
                  std::vector<unsigned char>& buffer,
                  std::wstring& error) {
    ULONG size = 0;
    DWORD result = GetExtendedUdpTable(
        nullptr, &size, FALSE, family, UDP_TABLE_OWNER_PID, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER && result != NO_ERROR) {
        error = L"GetExtendedUdpTable size query failed: " +
                std::to_wstring(result);
        return false;
    }
    if (size == 0) {
        buffer.clear();
        return true;
    }

    buffer.resize(size);
    result = GetExtendedUdpTable(
        buffer.data(), &size, FALSE, family, UDP_TABLE_OWNER_PID, 0);
    if (result != NO_ERROR) {
        error = L"GetExtendedUdpTable failed: " +
                std::to_wstring(result);
        return false;
    }
    buffer.resize(size);
    return true;
}

std::wstring QueryCommandLine(HANDLE process) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) {
        return {};
    }
    const auto query = reinterpret_cast<NtQueryInformationProcessFunction>(
        GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (!query) {
        return {};
    }

    ULONG required = 0;
    query(process, kProcessCommandLineInformation,
          nullptr, 0, &required);
    if (required < sizeof(UNICODE_STRING) ||
        required > kMaxCommandLineBuffer) {
        return {};
    }

    std::vector<unsigned char> buffer(required);
    const NTSTATUS status = query(
        process, kProcessCommandLineInformation,
        buffer.data(), required, &required);
    if (status < 0 || required < sizeof(UNICODE_STRING)) {
        return {};
    }

    const auto* commandLine =
        reinterpret_cast<const UNICODE_STRING*>(buffer.data());
    if (!commandLine->Buffer || commandLine->Length == 0 ||
        commandLine->Length % sizeof(wchar_t) != 0) {
        return {};
    }

    const auto bufferStart =
        reinterpret_cast<std::uintptr_t>(buffer.data());
    const auto bufferEnd = bufferStart + buffer.size();
    const auto stringStart =
        reinterpret_cast<std::uintptr_t>(commandLine->Buffer);
    if (stringStart < bufferStart || stringStart > bufferEnd ||
        commandLine->Length > bufferEnd - stringStart) {
        return {};
    }

    return std::wstring(
        commandLine->Buffer,
        commandLine->Length / sizeof(wchar_t));
}

ProcessDetails GetProcessDetails(
    DWORD processId,
    bool includeCommandLine) {
    ProcessDetails details;
    details.name = L"PID-" + std::to_wstring(processId);
    details.path = L"<unavailable>";

    HANDLE process = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) {
        return details;
    }

    std::vector<wchar_t> path(32768);
    DWORD pathLength = static_cast<DWORD>(path.size());
    if (QueryFullProcessImageNameW(
            process, 0, path.data(), &pathLength)) {
        details.path.assign(path.data(), pathLength);
        details.name =
            std::filesystem::path(details.path).filename().wstring();
    }
    if (includeCommandLine) {
        details.commandLine = QueryCommandLine(process);
    }
    CloseHandle(process);
    return details;
}

template <typename AddActivity>
void AddProcessActivity(
    DWORD processId,
    const std::wstring& protocol,
    const std::wstring& state,
    const std::wstring& localEndpoint,
    const std::wstring& remoteEndpoint,
    bool includeCommandLine,
    std::unordered_map<DWORD, ProcessDetails>& processCache,
    AddActivity addActivity) {
    auto iterator = processCache.find(processId);
    if (iterator == processCache.end()) {
        iterator = processCache.emplace(
            processId,
            GetProcessDetails(processId, includeCommandLine)).first;
    }

    clinic::ProcessNetworkActivity activity;
    activity.processId = processId;
    activity.processName = iterator->second.name;
    activity.executablePath = iterator->second.path;
    activity.commandLine = iterator->second.commandLine;
    activity.protocol = protocol;
    activity.state = state;
    activity.localEndpoint = localEndpoint;
    activity.remoteEndpoint = remoteEndpoint;
    addActivity(std::move(activity));
}

} // namespace

namespace clinic {

bool CollectProcessNetworkActivity(
    std::vector<ProcessNetworkActivity>& activities,
    bool includeCommandLine,
    std::wstring& error) {
    std::vector<unsigned char> tcp4;
    std::vector<unsigned char> tcp6;
    std::vector<unsigned char> udp4;
    std::vector<unsigned char> udp6;
    if (!ReadTcpTable(AF_INET, tcp4, error) ||
        !ReadTcpTable(AF_INET6, tcp6, error) ||
        !ReadUdpTable(AF_INET, udp4, error) ||
        !ReadUdpTable(AF_INET6, udp6, error)) {
        return false;
    }

    std::vector<ProcessNetworkActivity> collected;
    std::unordered_map<DWORD, ProcessDetails> processCache;
    const auto addActivity =
        [&collected](ProcessNetworkActivity activity) {
            collected.push_back(std::move(activity));
        };

    if (!tcp4.empty()) {
        const auto* table =
            reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(tcp4.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto& row = table->table[i];
            if (row.dwState != MIB_TCP_STATE_ESTAB) {
                continue;
            }
            AddProcessActivity(
                row.dwOwningPid, L"TCP", L"ESTABLISHED",
                FormatEndpoint(FormatIpv4(row.dwLocalAddr),
                               row.dwLocalPort, false),
                FormatEndpoint(FormatIpv4(row.dwRemoteAddr),
                               row.dwRemotePort, false),
                includeCommandLine, processCache, addActivity);
        }
    }

    if (!tcp6.empty()) {
        const auto* table =
            reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(tcp6.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto& row = table->table[i];
            if (row.dwState != MIB_TCP_STATE_ESTAB) {
                continue;
            }
            AddProcessActivity(
                row.dwOwningPid, L"TCP", L"ESTABLISHED",
                FormatEndpoint(FormatIpv6(row.ucLocalAddr),
                               row.dwLocalPort, true),
                FormatEndpoint(FormatIpv6(row.ucRemoteAddr),
                               row.dwRemotePort, true),
                includeCommandLine, processCache, addActivity);
        }
    }

    if (!udp4.empty()) {
        const auto* table =
            reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(udp4.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto& row = table->table[i];
            AddProcessActivity(
                row.dwOwningPid, L"UDP", L"BOUND_SOCKET",
                FormatEndpoint(FormatIpv4(row.dwLocalAddr),
                               row.dwLocalPort, false),
                L"-", includeCommandLine, processCache, addActivity);
        }
    }

    if (!udp6.empty()) {
        const auto* table =
            reinterpret_cast<const MIB_UDP6TABLE_OWNER_PID*>(udp6.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto& row = table->table[i];
            AddProcessActivity(
                row.dwOwningPid, L"UDP", L"BOUND_SOCKET",
                FormatEndpoint(FormatIpv6(row.ucLocalAddr),
                               row.dwLocalPort, true),
                L"-", includeCommandLine, processCache, addActivity);
        }
    }

    std::sort(
        collected.begin(), collected.end(),
        [](const ProcessNetworkActivity& left,
           const ProcessNetworkActivity& right) {
            if (left.processId != right.processId) {
                return left.processId < right.processId;
            }
            if (left.protocol != right.protocol) {
                return left.protocol < right.protocol;
            }
            if (left.localEndpoint != right.localEndpoint) {
                return left.localEndpoint < right.localEndpoint;
            }
            return left.remoteEndpoint < right.remoteEndpoint;
        });
    activities = std::move(collected);
    return true;
}

} // namespace clinic
