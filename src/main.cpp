#include "clinic/config.h"
#include "clinic/logger.h"
#include "clinic/network_monitor.h"
#include "clinic/updater.h"

#include <windows.h>
#include <winsvc.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <thread>
#include <vector>

namespace {

constexpr wchar_t kServiceName[] = L"ClinicNetworkGuard";
constexpr wchar_t kServiceDisplayName[] =
    L"Clinic Network Guard";
constexpr wchar_t kDefaultConfig[] =
    L"C:\\ProgramData\\ClinicNetworkGuard\\config\\config.ini";

std::wstring JsonEscape(const std::wstring& value);

std::wstring JsonArray(const std::vector<std::wstring>& values);

std::wstring JsonAddressArray(
    const std::vector<clinic::Address>& addresses);

std::wstring SnapshotJson(const clinic::NetworkSnapshot& snapshot) {
    std::wstring result = L"\"adapters\":[";
    for (std::size_t i = 0; i < snapshot.adapters.size(); ++i) {
        const auto& adapter = snapshot.adapters[i];
        if (i != 0) {
            result += L",";
        }

        result += L"{";
        result += L"\"id\":\"" + JsonEscape(adapter.id) + L"\",";
        result += L"\"name\":\"" + JsonEscape(adapter.name) + L"\",";
        result += L"\"description\":\"" +
                  JsonEscape(adapter.description) + L"\",";
        result += L"\"status\":\"" + JsonEscape(adapter.status) + L"\",";
        result += L"\"type\":" + std::to_wstring(adapter.type) + L",";
        result += L"\"index\":" + std::to_wstring(adapter.index) + L",";
        result += L"\"dhcp\":" +
                  std::wstring(adapter.dhcpEnabled ? L"true" : L"false") +
                  L",";
        result += L"\"ipv4\":" + JsonAddressArray(adapter.ipv4) +
                  L",";
        result += L"\"ipv6\":" + JsonAddressArray(adapter.ipv6) +
                  L",";
        result += L"\"gateways\":" + JsonArray(adapter.gateways) + L",";
        result += L"\"dns\":" + JsonArray(adapter.dnsServers);
        result += L"}";
    }
    result += L"]";
    return result;
}

bool SnapshotsEqual(const clinic::NetworkSnapshot& left,
                    const clinic::NetworkSnapshot& right) {
    if (left.adapters.size() != right.adapters.size()) {
        return false;
    }
    for (std::size_t i = 0; i < left.adapters.size(); ++i) {
        const auto& a = left.adapters[i];
        const auto& b = right.adapters[i];
        if (a.id != b.id || a.name != b.name ||
            a.description != b.description || a.status != b.status ||
            a.type != b.type || a.index != b.index ||
            a.dhcpEnabled != b.dhcpEnabled ||
            a.ipv4.size() != b.ipv4.size() ||
            a.ipv6.size() != b.ipv6.size() ||
            a.gateways != b.gateways || a.dnsServers != b.dnsServers) {
            return false;
        }
        for (std::size_t j = 0; j < a.ipv4.size(); ++j) {
            if (a.ipv4[j].address != b.ipv4[j].address ||
                a.ipv4[j].prefixLength != b.ipv4[j].prefixLength) {
                return false;
            }
        }
        for (std::size_t j = 0; j < a.ipv6.size(); ++j) {
            if (a.ipv6[j].address != b.ipv6[j].address ||
                a.ipv6[j].prefixLength != b.ipv6[j].prefixLength) {
                return false;
            }
        }
    }
    return true;
}

std::wstring JsonEscape(const std::wstring& value) {
    std::wstringstream out;
    for (wchar_t ch : value) {
        switch (ch) {
        case L'"': out << L"\\\""; break;
        case L'\\': out << L"\\\\"; break;
        case L'\b': out << L"\\b"; break;
        case L'\f': out << L"\\f"; break;
        case L'\n': out << L"\\n"; break;
        case L'\r': out << L"\\r"; break;
        case L'\t': out << L"\\t"; break;
        default:
            if (ch >= 0 && ch <= 0x1F) {
                out << L"\\u" << std::hex << std::setw(4)
                    << std::setfill(L'0') << static_cast<unsigned>(ch)
                    << std::dec;
            } else {
                out << ch;
            }
        }
    }
    return out.str();
}

std::wstring JsonArray(const std::vector<std::wstring>& values) {
    std::wstring result = L"[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            result += L",";
        }
        result += L"\"" + JsonEscape(values[i]) + L"\"";
    }
    result += L"]";
    return result;
}

std::wstring JsonAddressArray(
    const std::vector<clinic::Address>& addresses) {
    std::wstring result = L"[";
    for (std::size_t i = 0; i < addresses.size(); ++i) {
        if (i != 0) {
            result += L",";
        }
        result += L"{\"address\":\"" +
                  JsonEscape(addresses[i].address) + L"\"," +
                  L"\"prefix\":" +
                  std::to_wstring(addresses[i].prefixLength) + L"}";
    }
    result += L"]";
    return result;
}

SERVICE_STATUS g_status{};
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
std::atomic_bool g_running = true;

void SetStatus(DWORD state, DWORD win32ExitCode = NO_ERROR) {
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = win32ExitCode;
    SetServiceStatus(g_statusHandle, &g_status);
}

void WINAPI ServiceControl(DWORD control) {
    if (control == SERVICE_CONTROL_STOP ||
        control == SERVICE_CONTROL_SHUTDOWN) {
        g_running = false;
        SetStatus(SERVICE_STOP_PENDING);
    }
}

bool MonitorLoop(clinic::Logger& logger,
                 const clinic::Config& config,
                 bool allowUpdates) {
    clinic::NetworkMonitor monitor;
    clinic::NetworkSnapshot baseline;
    bool haveBaseline = false;
    auto lastChange = std::chrono::steady_clock::now();
    auto nextUpdateCheck = std::chrono::steady_clock::now() +
                           std::chrono::seconds(60);

    while (g_running) {
        const auto now = std::chrono::steady_clock::now();
        if (allowUpdates && config.autoUpdateEnabled &&
            now >= nextUpdateCheck) {
            std::wstring latestVersion;
            std::wstring updateError;
            bool updateAvailable = false;
            if (!clinic::CheckLatestRelease(
                    clinic::CurrentVersion(), latestVersion,
                    updateAvailable, updateError)) {
                logger.Write(
                    L"UPDATE_CHECK_ERROR",
                    L"\"error\":\"" + JsonEscape(updateError) + L"\"");
                nextUpdateCheck =
                    now + std::chrono::minutes(15);
            } else if (!updateAvailable) {
                nextUpdateCheck =
                    now + std::chrono::seconds(
                              std::max<std::uint32_t>(
                                  60, config.updateCheckIntervalSeconds));
            } else {
                std::filesystem::path stagedApplication;
                std::filesystem::path stagedUpdater;
                const std::filesystem::path stagingRoot =
                    L"C:\\ProgramData\\ClinicNetworkGuard\\updates";
                if (!clinic::StageRelease(
                        latestVersion, stagingRoot,
                        stagedApplication, stagedUpdater,
                        updateError)) {
                    logger.Write(
                        L"UPDATE_DOWNLOAD_ERROR",
                        L"\"version\":\"" + JsonEscape(latestVersion) +
                            L"\",\"error\":\"" +
                            JsonEscape(updateError) + L"\"");
                    nextUpdateCheck =
                        now + std::chrono::minutes(15);
                } else if (!clinic::LaunchStagedUpdate(
                               stagedApplication, stagedUpdater,
                               updateError)) {
                    logger.Write(
                        L"UPDATE_LAUNCH_ERROR",
                        L"\"version\":\"" + JsonEscape(latestVersion) +
                            L"\",\"error\":\"" +
                            JsonEscape(updateError) + L"\"");
                    nextUpdateCheck =
                        now + std::chrono::minutes(15);
                } else {
                    logger.Write(
                        L"UPDATE_STARTED",
                        L"\"current_version\":\"" +
                            JsonEscape(clinic::CurrentVersion()) +
                            L"\",\"new_version\":\"" +
                            JsonEscape(latestVersion) + L"\"");
                    return true;
                }
            }
        }

        clinic::NetworkSnapshot current;
        std::wstring error;
        if (!monitor.Collect(current, error)) {
            logger.Write(L"COLLECTION_ERROR",
                         L"\"error\":\"" + JsonEscape(error) + L"\"");
        } else if (!haveBaseline) {
            baseline = std::move(current);
            haveBaseline = true;
            logger.Write(
                L"INITIAL_SNAPSHOT",
                L"\"computer\":\"" +
                    JsonEscape(config.computerLabel) +
                    L"\"," + SnapshotJson(baseline));
        } else if (!SnapshotsEqual(baseline, current)) {
            const auto changeTime = std::chrono::steady_clock::now();
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::seconds>(
                    changeTime - lastChange)
                    .count();
            if (elapsed >= static_cast<long long>(
                              config.debounceSeconds)) {
                logger.Write(
                    L"NETWORK_CHANGE",
                    L"\"computer\":\"" +
                        JsonEscape(config.computerLabel) +
                        L"\"," + SnapshotJson(current));
                baseline = std::move(current);
                lastChange = changeTime;
            }
        }

        for (std::uint32_t i = 0;
             i < std::max<std::uint32_t>(
                     1, config.snapshotIntervalSeconds) &&
             g_running;
             ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    return false;
}

void WINAPI ServiceMain(DWORD,
                        LPWSTR*) {
    g_statusHandle =
        RegisterServiceCtrlHandlerW(kServiceName, ServiceControl);
    if (!g_statusHandle) {
        return;
    }

    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwControlsAccepted =
        SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 5000;
    SetStatus(SERVICE_START_PENDING);

    const clinic::Config config =
        clinic::LoadConfig(kDefaultConfig);
    clinic::Logger logger(config.logDirectory,
                          config.logMaxSizeBytes,
                          config.rotatedFiles);

    SetStatus(SERVICE_RUNNING);
    if (MonitorLoop(logger, config, true)) {
        SetStatus(SERVICE_STOP_PENDING);
    }
    SetStatus(SERVICE_STOPPED);
}

int ConsoleMode(const clinic::Config& config) {
    std::wcout << L"Clinic Network Guard console mode\n";
    std::wcout << L"Config: C:\\ProgramData\\ClinicNetworkGuard\\config\\config.ini\n";
    clinic::Logger logger(config.logDirectory,
                          config.logMaxSizeBytes,
                          config.rotatedFiles);
    std::thread worker([&logger, &config]() {
        MonitorLoop(logger, config, false);
    });
    std::wcout << L"Press Ctrl+C to stop.\n";
    std::wcin.get();
    g_running = false;
    worker.join();
    return 0;
}

bool InstallService() {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        std::wcerr << L"OpenSCManager failed: "
                   << GetLastError() << L"\n";
        return false;
    }

    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    const std::wstring binaryPath =
        L"\"" + std::wstring(executable) + L"\"";

    SC_HANDLE service = CreateServiceW(
        scm,
        kServiceName,
        kServiceDisplayName,
        SERVICE_ALL_ACCESS,
        SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL,
        binaryPath.c_str(),
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr);

    if (!service) {
        const DWORD error = GetLastError();
        CloseServiceHandle(scm);
        if (error == ERROR_SERVICE_EXISTS) {
            std::wcout << L"Service already installed.\n";
            return true;
        }
        std::wcerr << L"CreateService failed: " << error << L"\n";
        return false;
    }

    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    std::wcout << L"Service installed.\n";
    return true;
}

bool UninstallService() {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        return false;
    }
    SC_HANDLE service =
        OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE);
    if (!service) {
        CloseServiceHandle(scm);
        std::wcout << L"Service is not installed.\n";
        return true;
    }

    SERVICE_STATUS status{};
    ControlService(service, SERVICE_CONTROL_STOP, &status);
    DeleteService(service);
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    std::wcout << L"Service uninstalled.\n";
    return true;
}

bool ShowStatus() {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        return false;
    }
    SC_HANDLE service =
        OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    if (!service) {
        std::wcout << L"NOT_INSTALLED\n";
        CloseServiceHandle(scm);
        return true;
    }

    SERVICE_STATUS status{};
    if (QueryServiceStatus(service, &status)) {
        const wchar_t* text = L"UNKNOWN";
        switch (status.dwCurrentState) {
        case SERVICE_RUNNING: text = L"RUNNING"; break;
        case SERVICE_STOPPED: text = L"STOPPED"; break;
        case SERVICE_START_PENDING: text = L"START_PENDING"; break;
        case SERVICE_STOP_PENDING: text = L"STOP_PENDING"; break;
        case SERVICE_PAUSED: text = L"PAUSED"; break;
        default: break;
        }
        std::wcout << text << L"\n";
    }
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return true;
}

int RunApplication(int argc, wchar_t* argv[]) {
    const clinic::Config config =
        clinic::LoadConfig(kDefaultConfig);

    if (argc >= 2) {
        const std::wstring command = argv[1];
        if (command == L"--console") {
            return ConsoleMode(config);
        }
        if (command == L"--install") {
            return InstallService() ? 0 : 1;
        }
        if (command == L"--uninstall") {
            return UninstallService() ? 0 : 1;
        }
        if (command == L"--status") {
            return ShowStatus() ? 0 : 1;
        }
        if (command == L"--version") {
            std::wcout << clinic::CurrentVersion() << L"\n";
            return 0;
        }
        if (command == L"--check-update") {
            std::wstring latestVersion;
            std::wstring error;
            bool updateAvailable = false;
            if (!clinic::CheckLatestRelease(
                    clinic::CurrentVersion(), latestVersion,
                    updateAvailable, error)) {
                std::wcerr << L"Update check failed: "
                           << error << L"\n";
                return 1;
            }
            std::wcout << L"Current version: "
                       << clinic::CurrentVersion() << L"\n"
                       << L"Latest version: " << latestVersion << L"\n"
                       << (updateAvailable
                               ? L"Update available.\n"
                               : L"Already up to date.\n");
            return 0;
        }
        std::wcout
            << L"Usage:\n"
            << L"  --console\n"
            << L"  --install\n"
            << L"  --uninstall\n"
            << L"  --status\n"
            << L"  --version\n"
            << L"  --check-update\n";
        return 1;
    }

    SERVICE_TABLE_ENTRYW table[]{
        {const_cast<LPWSTR>(kServiceName), ServiceMain},
        {nullptr, nullptr},
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        std::wcerr << L"Unable to start service: "
                   << GetLastError() << L"\n";
        return 1;
    }
    return 0;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return 1;
    }
    const int result = RunApplication(argc, argv);
    LocalFree(argv);
    return result;
}
