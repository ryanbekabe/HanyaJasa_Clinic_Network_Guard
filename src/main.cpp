#include "clinic/config.h"
#include "clinic/crypto.h"
#include "clinic/logger.h"
#include "clinic/network_monitor.h"
#include "clinic/telegram.h"
#include "clinic/updater.h"

#include <windows.h>
#include <winsvc.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <system_error>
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

std::wstring JoinAddresses(
    const std::vector<clinic::Address>& addresses) {
    std::wstring result;
    for (const auto& address : addresses) {
        if (!result.empty()) {
            result += L", ";
        }
        result += address.address + L"/" +
                  std::to_wstring(address.prefixLength);
    }
    return result.empty() ? L"none" : result;
}

std::wstring JoinValues(const std::vector<std::wstring>& values) {
    std::wstring result;
    for (const auto& value : values) {
        if (!result.empty()) {
            result += L", ";
        }
        result += value;
    }
    return result.empty() ? L"none" : result;
}

struct ProcessActivitySample {
    SYSTEMTIME capturedAt{};
    std::vector<clinic::ProcessNetworkActivity> activities;
};

std::vector<std::chrono::steady_clock::time_point>
PlanProcessSampleTimes(
    std::chrono::steady_clock::time_point windowStart,
    std::uint32_t intervalSeconds,
    std::uint32_t sampleCount) {
    const std::uint32_t intervalMinutes = intervalSeconds / 60;
    if (intervalMinutes < 2) {
        return {};
    }

    static std::mt19937 generator(std::random_device{}());
    std::uniform_int_distribution<std::uint32_t> minuteDistribution(
        1, intervalMinutes - 1);
    std::vector<std::uint32_t> minutes;
    const std::uint32_t requestedCount =
        std::min<std::uint32_t>(10, sampleCount);
    while (minutes.size() < requestedCount) {
        const std::uint32_t candidate = minuteDistribution(generator);
        if (std::find(minutes.begin(), minutes.end(), candidate) ==
            minutes.end()) {
            minutes.push_back(candidate);
        }
    }
    std::sort(minutes.begin(), minutes.end());

    std::vector<std::chrono::steady_clock::time_point> schedule;
    schedule.reserve(minutes.size());
    for (const std::uint32_t minute : minutes) {
        schedule.push_back(windowStart + std::chrono::minutes(minute));
    }
    return schedule;
}

std::wstring NetworkReport(
    const clinic::Config& config,
    const clinic::NetworkSnapshot& snapshot,
    const std::vector<ProcessActivitySample>& processSamples) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::wstringstream report;
    report << L"Computer: " << config.computerLabel << L"\n"
           << L"Time: " << now.wYear << L'-'
           << std::setw(2) << std::setfill(L'0') << now.wMonth << L'-'
           << std::setw(2) << now.wDay << L' '
           << std::setw(2) << now.wHour << L':'
           << std::setw(2) << now.wMinute << L':'
           << std::setw(2) << now.wSecond << L" local\n"
           << L"Observed network state; this report does not attribute cause.\n";

    for (const auto& adapter : snapshot.adapters) {
        report << L"\nAdapter: " << adapter.name
               << L" (" << adapter.status << L")\n"
               << L"  DHCPv4: "
               << (adapter.dhcpEnabled ? L"enabled" : L"disabled")
               << L"\n"
               << L"  IPv4: " << JoinAddresses(adapter.ipv4) << L"\n"
               << L"  IPv6: " << JoinAddresses(adapter.ipv6) << L"\n"
               << L"  Gateways: " << JoinValues(adapter.gateways) << L"\n"
               << L"  DNS: " << JoinValues(adapter.dnsServers) << L"\n";
    }

    report << L"\nProcess network samples:\n";
    if (!config.processNetworkActivityEnabled) {
        report << L"  disabled in config\n";
    } else if (processSamples.empty()) {
        report << L"  no samples captured in this interval\n";
    }
    for (std::size_t sampleIndex = 0;
         sampleIndex < processSamples.size(); ++sampleIndex) {
        const SYSTEMTIME& capturedAt =
            processSamples[sampleIndex].capturedAt;
        report << L"\n  Sample " << sampleIndex + 1 << L" at "
               << capturedAt.wYear << L'-'
               << std::setw(2) << std::setfill(L'0')
               << capturedAt.wMonth << L'-'
               << std::setw(2) << capturedAt.wDay << L' '
               << std::setw(2) << capturedAt.wHour << L':'
               << std::setw(2) << capturedAt.wMinute << L':'
               << std::setw(2) << capturedAt.wSecond << L"\n";
        if (processSamples[sampleIndex].activities.empty()) {
            report << L"    No active TCP connections or UDP sockets.\n";
        }
        for (const auto& activity :
             processSamples[sampleIndex].activities) {
            report << L"    " << activity.processName
                   << L" (PID " << activity.processId << L")\n"
                   << L"      Path: " << activity.executablePath << L"\n"
                   << L"      Protocol/state: " << activity.protocol << L"/"
                   << activity.state << L"\n"
                   << L"      Local: " << activity.localEndpoint << L"\n";
            if (activity.protocol == L"TCP") {
                report << L"      Remote: "
                       << activity.remoteEndpoint << L"\n";
            }
            if (config.telegramIncludeProcessCommandLine &&
                !activity.commandLine.empty()) {
                report << L"      Command: "
                       << activity.commandLine << L"\n";
            }
        }
    }
    return report.str();
}

std::wstring SnapshotJson(const clinic::NetworkSnapshot& snapshot,
                          bool includeProcessCommandLine) {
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
    result += L"],\"process_network_activity\":[";
    for (std::size_t i = 0;
         i < snapshot.processNetworkActivity.size(); ++i) {
        const auto& activity = snapshot.processNetworkActivity[i];
        if (i != 0) {
            result += L",";
        }
        result += L"{";
        result += L"\"pid\":" +
                  std::to_wstring(activity.processId) + L",";
        result += L"\"process_name\":\"" +
                  JsonEscape(activity.processName) + L"\",";
        result += L"\"path\":\"" +
                  JsonEscape(activity.executablePath) + L"\",";
        result += L"\"protocol\":\"" +
                  JsonEscape(activity.protocol) + L"\",";
        result += L"\"state\":\"" +
                  JsonEscape(activity.state) + L"\",";
        result += L"\"local_endpoint\":\"" +
                  JsonEscape(activity.localEndpoint) + L"\",";
        result += L"\"remote_endpoint\":\"" +
                  JsonEscape(activity.remoteEndpoint) + L"\"";
        if (includeProcessCommandLine) {
            result += L",\"command_line\":\"" +
                      JsonEscape(activity.commandLine) + L"\"";
        }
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
    if (left.processNetworkActivity.size() !=
        right.processNetworkActivity.size()) {
        return false;
    }
    for (std::size_t i = 0;
         i < left.processNetworkActivity.size(); ++i) {
        const auto& a = left.processNetworkActivity[i];
        const auto& b = right.processNetworkActivity[i];
        if (a.processId != b.processId ||
            a.processName != b.processName ||
            a.executablePath != b.executablePath ||
            a.commandLine != b.commandLine ||
            a.protocol != b.protocol || a.state != b.state ||
            a.localEndpoint != b.localEndpoint ||
            a.remoteEndpoint != b.remoteEndpoint) {
            return false;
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
                 bool allowUpdates,
                 clinic::TelegramNotifier* telegram) {
    clinic::NetworkMonitor monitor;
    clinic::NetworkSnapshot baseline;
    bool haveBaseline = false;
    auto lastChange = std::chrono::steady_clock::now();
    auto nextTelegramReport =
        std::chrono::steady_clock::time_point::max();
    std::vector<std::chrono::steady_clock::time_point>
        processSampleSchedule;
    std::size_t nextProcessSample = 0;
    std::vector<ProcessActivitySample> processSamples;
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
        } else {
            if (!haveBaseline) {
                baseline = std::move(current);
                haveBaseline = true;
                std::vector<ProcessActivitySample> initialProcessSamples;
                if (config.processNetworkActivityEnabled) {
                    clinic::NetworkSnapshot processSnapshot;
                    std::wstring sampleError;
                    if (!monitor.Collect(
                            processSnapshot, sampleError, true,
                            config.processCommandLineEnabled)) {
                        logger.Write(
                            L"PROCESS_ACTIVITY_INITIAL_SAMPLE_ERROR",
                            L"\"error\":\"" +
                                JsonEscape(sampleError) + L"\"");
                    } else if (!processSnapshot.processActivityError.empty()) {
                        logger.Write(
                            L"PROCESS_ACTIVITY_INITIAL_SAMPLE_ERROR",
                            L"\"error\":\"" +
                                JsonEscape(
                                    processSnapshot.processActivityError) +
                                L"\"");
                    } else {
                        ProcessActivitySample sample;
                        GetLocalTime(&sample.capturedAt);
                        logger.Write(
                            L"PROCESS_ACTIVITY_INITIAL_SAMPLE",
                            L"\"computer\":\"" +
                                JsonEscape(config.computerLabel) +
                                L"\"," + SnapshotJson(
                                              processSnapshot,
                                              config.processCommandLineEnabled));
                        sample.activities = std::move(
                            processSnapshot.processNetworkActivity);
                        initialProcessSamples.push_back(
                            std::move(sample));
                    }
                }
                logger.Write(
                    L"INITIAL_SNAPSHOT",
                    L"\"computer\":\"" +
                        JsonEscape(config.computerLabel) +
                        L"\"," + SnapshotJson(
                                      baseline,
                                      config.processCommandLineEnabled));
                if (telegram) {
                    telegram->Submit(
                        L"INITIAL_SNAPSHOT",
                        NetworkReport(
                            config, baseline,
                            initialProcessSamples));
                }
                const auto windowStart =
                    std::chrono::steady_clock::now();
                nextTelegramReport =
                    windowStart + std::chrono::seconds(
                                      config.telegramReportIntervalSeconds);
                if (config.processNetworkActivityEnabled) {
                    processSampleSchedule = PlanProcessSampleTimes(
                        windowStart,
                        config.telegramReportIntervalSeconds,
                        config.processSamplesPerReport);
                }
            } else {
                if (!SnapshotsEqual(baseline, current)) {
                    const auto changeTime =
                        std::chrono::steady_clock::now();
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
                                L"\"," + SnapshotJson(
                                              current,
                                              config.processCommandLineEnabled));
                        baseline = std::move(current);
                        lastChange = changeTime;
                    }
                }

            }
        }

        if (haveBaseline &&
            config.processNetworkActivityEnabled &&
            nextProcessSample < processSampleSchedule.size() &&
            std::chrono::steady_clock::now() >=
                processSampleSchedule[nextProcessSample]) {
            clinic::NetworkSnapshot processSnapshot;
            std::wstring sampleError;
            if (!monitor.Collect(
                    processSnapshot, sampleError, true,
                    config.processCommandLineEnabled)) {
                logger.Write(
                    L"PROCESS_ACTIVITY_SAMPLE_ERROR",
                    L"\"error\":\"" + JsonEscape(sampleError) + L"\"");
            } else if (!processSnapshot.processActivityError.empty()) {
                logger.Write(
                    L"PROCESS_ACTIVITY_SAMPLE_ERROR",
                    L"\"error\":\"" +
                        JsonEscape(
                            processSnapshot.processActivityError) + L"\"");
            } else {
                ProcessActivitySample sample;
                GetLocalTime(&sample.capturedAt);
                const std::size_t sampleNumber =
                    processSamples.size() + 1;
                logger.Write(
                    L"PROCESS_ACTIVITY_SAMPLE",
                    L"\"sample_number\":" +
                        std::to_wstring(sampleNumber) + L"," +
                        SnapshotJson(
                            processSnapshot,
                            config.processCommandLineEnabled));
                sample.activities =
                    std::move(processSnapshot.processNetworkActivity);
                processSamples.push_back(std::move(sample));
            }
            ++nextProcessSample;
        }

        if (haveBaseline && telegram &&
            std::chrono::steady_clock::now() >= nextTelegramReport) {
            telegram->Submit(
                L"PERIODIC_SNAPSHOT",
                NetworkReport(
                    config, baseline, processSamples));
            processSamples.clear();
            const auto windowStart = std::chrono::steady_clock::now();
            nextTelegramReport =
                windowStart + std::chrono::seconds(
                                  config.telegramReportIntervalSeconds);
            if (config.processNetworkActivityEnabled) {
                processSampleSchedule = PlanProcessSampleTimes(
                    windowStart,
                    config.telegramReportIntervalSeconds,
                    config.processSamplesPerReport);
                nextProcessSample = 0;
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
    clinic::TelegramNotifier telegram(config, logger);
    telegram.Start();

    SetStatus(SERVICE_RUNNING);
    const bool updateStarted =
        MonitorLoop(logger, config, true, &telegram);
    telegram.Stop();
    if (updateStarted) {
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
    clinic::TelegramNotifier telegram(config, logger);
    telegram.Start();
    std::thread worker([&logger, &config, &telegram]() {
        MonitorLoop(logger, config, false, &telegram);
    });
    std::wcout << L"Press Ctrl+C to stop.\n";
    std::wcin.get();
    g_running = false;
    worker.join();
    telegram.Stop();
    return 0;
}

bool SamePath(const std::filesystem::path& left,
              const std::filesystem::path& right) {
    return _wcsicmp(left.lexically_normal().c_str(),
                    right.lexically_normal().c_str()) == 0;
}

bool CopyIfDifferent(const std::filesystem::path& source,
                     const std::filesystem::path& destination,
                     std::wstring& error) {
    if (SamePath(source, destination)) {
        return true;
    }
    if (!CopyFileW(source.c_str(), destination.c_str(), FALSE)) {
        error = L"Unable to copy " + source.filename().wstring() +
                L" to the permanent install folder: " +
                std::to_wstring(GetLastError());
        return false;
    }
    return true;
}

bool InstallService() {
    std::wcout
        << L"This will copy Clinic Network Guard to "
        << L"C:\\Program Files\\ClinicNetworkGuard, register it to start "
        << L"automatically with Windows, and start the service now.\n"
        << L"Continue? [y/N]: ";
    std::wstring answer;
    if (!std::getline(std::wcin, answer) ||
        (answer != L"y" && answer != L"Y" &&
         answer != L"yes" && answer != L"YES")) {
        std::wcout << L"Installation cancelled; no changes were made.\n";
        return true;
    }

    wchar_t currentExecutable[MAX_PATH]{};
    const DWORD executableLength = GetModuleFileNameW(
        nullptr, currentExecutable, MAX_PATH);
    if (executableLength == 0 || executableLength >= MAX_PATH) {
        std::wcerr << L"Unable to determine the running executable path: "
                   << GetLastError() << L"\n";
        return false;
    }

    PWSTR programFilesRaw = nullptr;
    const HRESULT folderResult = SHGetKnownFolderPath(
        FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr,
        &programFilesRaw);
    if (FAILED(folderResult) || !programFilesRaw) {
        std::wcerr << L"Unable to locate Program Files: 0x"
                   << std::hex << static_cast<unsigned long>(folderResult)
                   << std::dec << L"\n";
        return false;
    }
    const std::filesystem::path installDirectory =
        std::filesystem::path(programFilesRaw) /
        L"ClinicNetworkGuard";
    CoTaskMemFree(programFilesRaw);

    SC_HANDLE scm = OpenSCManagerW(
        nullptr, nullptr,
        SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) {
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) {
            std::wcerr << L"Administrator permission is required. "
                       << L"Rerun the terminal as Administrator.\n";
        } else {
            std::wcerr << L"OpenSCManager failed: " << error << L"\n";
        }
        return false;
    }

    SC_HANDLE existing =
        OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
    if (existing) {
        CloseServiceHandle(existing);
        CloseServiceHandle(scm);
        std::wcout << L"Service already exists. Inspect it with "
                   << L"sc.exe qc ClinicNetworkGuard; remove it before "
                   << L"moving or reinstalling.\n";
        return false;
    }
    const DWORD openError = GetLastError();
    if (openError != ERROR_SERVICE_DOES_NOT_EXIST) {
        CloseServiceHandle(scm);
        std::wcerr << L"Unable to check existing service: "
                   << openError << L"\n";
        return false;
    }

    const std::filesystem::path sourceExecutable(currentExecutable);
    const std::filesystem::path installedExecutable =
        installDirectory / L"ClinicNetworkGuard.exe";
    const std::filesystem::path sourceUpdater =
        sourceExecutable.parent_path() / L"ClinicNetworkGuardUpdater.exe";
    const std::filesystem::path installedUpdater =
        installDirectory / L"ClinicNetworkGuardUpdater.exe";
    const DWORD updaterAttributes =
        GetFileAttributesW(sourceUpdater.c_str());
    const DWORD installedUpdaterAttributes =
        GetFileAttributesW(installedUpdater.c_str());
    const bool sourceUpdaterAvailable =
        updaterAttributes != INVALID_FILE_ATTRIBUTES &&
        (updaterAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    const bool installedUpdaterAvailable =
        installedUpdaterAttributes != INVALID_FILE_ATTRIBUTES &&
        (installedUpdaterAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    if (!sourceUpdaterAvailable && !installedUpdaterAvailable) {
        CloseServiceHandle(scm);
        std::wcerr
            << L"ClinicNetworkGuardUpdater.exe was not found beside the "
            << L"application. Extract the complete release ZIP and retry.\n";
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::create_directories(
        installDirectory, filesystemError);
    if (filesystemError) {
        CloseServiceHandle(scm);
        std::wcerr << L"Unable to create permanent install folder: "
                   << filesystemError.message().c_str() << L"\n";
        return false;
    }

    std::wstring copyError;
    if (!CopyIfDifferent(sourceExecutable, installedExecutable, copyError) ||
        (sourceUpdaterAvailable &&
         !CopyIfDifferent(sourceUpdater, installedUpdater, copyError))) {
        CloseServiceHandle(scm);
        std::wcerr << copyError << L"\n";
        return false;
    }

    const std::wstring binaryPath =
        L"\"" + installedExecutable.wstring() + L"\"";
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
        if (error == ERROR_SERVICE_MARKED_FOR_DELETE) {
            std::wcerr << L"Service is marked for deletion. Close "
                       << L"services.msc and retry after it disappears.\n";
        } else {
            std::wcerr << L"CreateService failed: " << error << L"\n";
        }
        return false;
    }

    std::wcout << L"Installed to " << installedExecutable.wstring()
               << L". Service will start automatically with Windows.\n";
    if (!StartServiceW(service, 0, nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) {
            std::wcerr << L"Service was installed but could not be started: "
                       << error << L". Start it with "
                       << L"sc.exe start ClinicNetworkGuard.\n";
            CloseServiceHandle(service);
            CloseServiceHandle(scm);
            return false;
        }
    }

    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    std::wcout << L"Service installed and started.\n";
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

bool GetInstalledServicePaths(
    std::filesystem::path& applicationPath,
    std::filesystem::path& updaterPath,
    std::wstring& error) {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        error = L"OpenSCManager failed: " +
                std::to_wstring(GetLastError()) +
                L". Run the terminal as Administrator.";
        return false;
    }

    SC_HANDLE service = OpenServiceW(
        scm, kServiceName, SERVICE_QUERY_CONFIG);
    if (!service) {
        error = L"Unable to open the installed service: " +
                std::to_wstring(GetLastError());
        CloseServiceHandle(scm);
        return false;
    }

    DWORD required = 0;
    QueryServiceConfigW(service, nullptr, 0, &required);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || required == 0) {
        error = L"Unable to read the installed service path: " +
                std::to_wstring(GetLastError());
        CloseServiceHandle(service);
        CloseServiceHandle(scm);
        return false;
    }

    std::vector<unsigned char> buffer(required);
    auto* serviceConfig =
        reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
    if (!QueryServiceConfigW(
            service, serviceConfig, required, &required)) {
        error = L"Unable to read the installed service path: " +
                std::to_wstring(GetLastError());
        CloseServiceHandle(service);
        CloseServiceHandle(scm);
        return false;
    }

    std::wstring binaryPath = serviceConfig->lpBinaryPathName;
    CloseServiceHandle(service);
    CloseServiceHandle(scm);

    if (binaryPath.empty() || binaryPath.front() != L'"') {
        error = L"Installed service path is not a quoted executable path";
        return false;
    }
    const std::size_t closingQuote = binaryPath.find(L'"', 1);
    if (closingQuote == std::wstring::npos) {
        error = L"Installed service path is malformed";
        return false;
    }

    applicationPath = binaryPath.substr(1, closingQuote - 1);
    if (_wcsicmp(applicationPath.filename().c_str(),
                 L"ClinicNetworkGuard.exe") != 0) {
        error = L"Installed service does not use ClinicNetworkGuard.exe";
        return false;
    }
    updaterPath =
        applicationPath.parent_path() / L"ClinicNetworkGuardUpdater.exe";

    const auto isRegularFile = [](const std::filesystem::path& path) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES &&
               (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    if (!isRegularFile(applicationPath) || !isRegularFile(updaterPath)) {
        error = L"Installed application or updater file was not found";
        return false;
    }
    return true;
}

bool StopInstalledService(std::wstring& error) {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        error = L"OpenSCManager failed: " +
                std::to_wstring(GetLastError());
        return false;
    }
    SC_HANDLE service = OpenServiceW(
        scm, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        error = L"Unable to open service for stopping: " +
                std::to_wstring(GetLastError());
        CloseServiceHandle(scm);
        return false;
    }

    SERVICE_STATUS_PROCESS status{};
    DWORD bytesNeeded = 0;
    bool stopped = QueryServiceStatusEx(
        service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<LPBYTE>(&status),
        sizeof(status), &bytesNeeded) != FALSE;
    if (!stopped) {
        error = L"Unable to query service status: " +
                std::to_wstring(GetLastError());
    } else if (status.dwCurrentState != SERVICE_STOPPED &&
               status.dwCurrentState != SERVICE_STOP_PENDING) {
        SERVICE_STATUS legacyStatus{};
        if (!ControlService(
                service, SERVICE_CONTROL_STOP, &legacyStatus)) {
            const DWORD stopError = GetLastError();
            if (stopError != ERROR_SERVICE_NOT_ACTIVE) {
                error = L"Unable to stop service: " +
                        std::to_wstring(stopError);
                stopped = false;
            }
        }
    }

    const ULONGLONG deadline = GetTickCount64() + 60000;
    while (stopped) {
        if (!QueryServiceStatusEx(
                service, SC_STATUS_PROCESS_INFO,
                reinterpret_cast<LPBYTE>(&status),
                sizeof(status), &bytesNeeded)) {
            error = L"Unable to query service status: " +
                    std::to_wstring(GetLastError());
            stopped = false;
            break;
        }
        if (status.dwCurrentState == SERVICE_STOPPED) {
            break;
        }
        if (GetTickCount64() >= deadline) {
            error = L"Timed out waiting for the service to stop";
            stopped = false;
            break;
        }
        Sleep(500);
    }

    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return stopped;
}

bool StartInstalledService(std::wstring& error) {
    SC_HANDLE scm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        error = L"OpenSCManager failed: " +
                std::to_wstring(GetLastError());
        return false;
    }
    SC_HANDLE service = OpenServiceW(
        scm, kServiceName, SERVICE_START);
    if (!service) {
        error = L"Unable to open service for restart: " +
                std::to_wstring(GetLastError());
        CloseServiceHandle(scm);
        return false;
    }

    const BOOL started = StartServiceW(service, 0, nullptr);
    const DWORD startError = started ? NO_ERROR : GetLastError();
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    if (!started && startError != ERROR_SERVICE_ALREADY_RUNNING) {
        error = L"Unable to restart service: " +
                std::to_wstring(startError);
        return false;
    }
    return true;
}

bool DownloadAndInstallUpdate(const std::wstring& version) {
    std::filesystem::path targetApplication;
    std::filesystem::path targetUpdater;
    std::wstring error;
    if (!GetInstalledServicePaths(
            targetApplication, targetUpdater, error)) {
        std::wcerr << error << L"\n";
        return false;
    }

    std::filesystem::path stagedApplication;
    std::filesystem::path stagedUpdater;
    const std::filesystem::path stagingRoot =
        L"C:\\ProgramData\\ClinicNetworkGuard\\updates";
    if (!clinic::StageRelease(
            version, stagingRoot, stagedApplication,
            stagedUpdater, error)) {
        std::wcerr << L"Unable to download and verify update: "
                   << error << L"\n";
        return false;
    }

    if (!StopInstalledService(error)) {
        std::wcerr << error << L"\n";
        return false;
    }
    std::wcout << L"Service stopped. Applying update " << version << L"...\n";
    if (!clinic::LaunchStagedUpdate(
            stagedApplication, stagedUpdater,
            targetApplication, targetUpdater, error)) {
        std::wcerr << L"Unable to start update helper: "
                   << error << L"\n";
        std::wstring startError;
        if (!StartInstalledService(startError)) {
            std::wcerr << startError << L"\n";
        }
        return false;
    }

    std::wcout << L"Update helper started. It will replace the files and "
               << L"restart the service. Check update.log for the result.\n";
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
        if (command == L"--enkrip") {
            std::wstring plaintext;
            if (argc >= 3) {
                plaintext = argv[2];
            } else {
                std::wcout << L"Value to encrypt: ";
                if (!std::getline(std::wcin, plaintext)) {
                    std::wcerr << L"Unable to read value.\n";
                    return 1;
                }
            }

            std::wstring encrypted;
            std::wstring error;
            if (!clinic::EncryptConfigSecret(
                    plaintext, encrypted, error)) {
                std::wcerr << error << L"\n";
                return 1;
            }
            std::wcout << encrypted << L"\n";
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
            if (updateAvailable) {
                DWORD consoleMode = 0;
                if (!GetConsoleMode(
                        GetStdHandle(STD_INPUT_HANDLE), &consoleMode)) {
                    std::wcout
                        << L"Run this command in an interactive, "
                        << L"Administrator terminal to install the update.\n";
                    return 0;
                }

                std::wcout << L"Download and install " << latestVersion
                           << L" now? The service will restart. [y/N]: ";
                std::wstring answer;
                if (!std::getline(std::wcin, answer) ||
                    (answer != L"y" && answer != L"Y" &&
                     answer != L"yes" && answer != L"YES")) {
                    std::wcout << L"Update cancelled.\n";
                    return 0;
                }
                return DownloadAndInstallUpdate(latestVersion) ? 0 : 1;
            }
            return 0;
        }
        std::wcout
            << L"Usage:\n"
            << L"  --console\n"
            << L"  --install\n"
            << L"  --uninstall\n"
            << L"  --status\n"
            << L"  --version\n"
            << L"  --enkrip [nilai]\n"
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
