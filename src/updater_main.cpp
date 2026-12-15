#include <windows.h>
#include <winsvc.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

constexpr wchar_t kServiceName[] = L"ClinicNetworkGuard";

bool IsRegularFile(const std::filesystem::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void Log(const std::wstring& message) {
    const std::filesystem::path logPath =
        L"C:\\ProgramData\\ClinicNetworkGuard\\logs\\update.log";
    std::error_code error;
    std::filesystem::create_directories(logPath.parent_path(), error);
    std::wofstream log(logPath, std::ios::app);
    if (log) {
        SYSTEMTIME now{};
        GetSystemTime(&now);
        log << now.wYear << L'-' << now.wMonth << L'-' << now.wDay
            << L'T' << now.wHour << L':' << now.wMinute << L':'
            << now.wSecond << L'Z' << L" " << message << L"\n";
    }
}

bool WaitForProcessToExit(DWORD processId) {
    HANDLE process =
        OpenProcess(SYNCHRONIZE, FALSE, processId);
    if (!process) {
        if (GetLastError() == ERROR_INVALID_PARAMETER) {
            return true;
        }
        Log(L"Cannot wait for the service process to exit.");
        return false;
    }

    const DWORD result = WaitForSingleObject(process, 120000);
    CloseHandle(process);
    if (result != WAIT_OBJECT_0) {
        Log(L"Timed out waiting for the service process to exit.");
        return false;
    }
    return true;
}

bool ReplaceBinary(const std::filesystem::path& staged,
                   const std::filesystem::path& target,
                   std::filesystem::path& backup,
                   bool& hadOriginal) {
    const std::filesystem::path temporary =
        target.wstring() + L".update-new";
    backup = target.wstring() + L".previous";
    hadOriginal = IsRegularFile(target);

    if (GetFileAttributesW(temporary.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(temporary.c_str());
    }
    if (GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(backup.c_str());
    }
    if (hadOriginal &&
        !CopyFileW(target.c_str(), backup.c_str(), FALSE)) {
        Log(L"Unable to back up an installed binary.");
        return false;
    }
    if (!CopyFileW(staged.c_str(), temporary.c_str(), FALSE)) {
        Log(L"Unable to copy a staged binary into the install directory.");
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING |
                         MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        Log(L"Unable to replace an installed binary.");
        return false;
    }
    return true;
}

bool RestoreBinary(const std::filesystem::path& target,
                   const std::filesystem::path& backup,
                   bool hadOriginal) {
    BOOL restored = FALSE;
    if (hadOriginal) {
        restored = MoveFileExW(
            backup.c_str(), target.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } else {
        restored = DeleteFileW(target.c_str()) ||
                   GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    if (!restored) {
        Log(L"Unable to restore an installed binary from its backup.");
    }
    return restored != FALSE;
}

SC_HANDLE OpenServiceHandle(SC_HANDLE& manager, DWORD access) {
    manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        return nullptr;
    }
    return OpenServiceW(manager, kServiceName, access);
}

bool WaitForServiceState(SC_HANDLE service,
                         DWORD desiredState,
                         DWORD timeoutMilliseconds) {
    const ULONGLONG deadline =
        GetTickCount64() + timeoutMilliseconds;
    SERVICE_STATUS_PROCESS status{};
    DWORD bytesNeeded = 0;
    do {
        if (!QueryServiceStatusEx(
                service, SC_STATUS_PROCESS_INFO,
                reinterpret_cast<LPBYTE>(&status),
                sizeof(status), &bytesNeeded)) {
            return false;
        }
        if (status.dwCurrentState == desiredState) {
            return true;
        }
        Sleep(500);
    } while (GetTickCount64() < deadline);
    return false;
}

bool StartServiceAndWait() {
    SC_HANDLE manager = nullptr;
    SC_HANDLE service =
        OpenServiceHandle(manager,
                          SERVICE_START | SERVICE_QUERY_STATUS);
    if (!service) {
        if (manager) {
            CloseServiceHandle(manager);
        }
        Log(L"Unable to open the service for restart.");
        return false;
    }

    SERVICE_STATUS_PROCESS status{};
    DWORD bytesNeeded = 0;
    bool started = QueryServiceStatusEx(
        service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<LPBYTE>(&status),
        sizeof(status), &bytesNeeded) != FALSE;
    if (started && status.dwCurrentState == SERVICE_STOP_PENDING) {
        started = WaitForServiceState(
            service, SERVICE_STOPPED, 60000);
        if (started) {
            started = QueryServiceStatusEx(
                service, SC_STATUS_PROCESS_INFO,
                reinterpret_cast<LPBYTE>(&status),
                sizeof(status), &bytesNeeded) != FALSE;
        }
    }
    if (started && status.dwCurrentState == SERVICE_STOPPED) {
        const BOOL startResult = StartServiceW(service, 0, nullptr);
        const DWORD startError = startResult ? NO_ERROR : GetLastError();
        started = startResult ||
                  startError == ERROR_SERVICE_ALREADY_RUNNING;
    } else if (started &&
               status.dwCurrentState != SERVICE_START_PENDING &&
               status.dwCurrentState != SERVICE_RUNNING) {
        started = false;
    }
    if (started) {
        started = WaitForServiceState(
            service, SERVICE_RUNNING, 60000);
    }

    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    if (!started) {
        Log(L"Updated service did not reach the running state.");
    }
    return started;
}

bool StopServiceAndWait() {
    SC_HANDLE manager = nullptr;
    SC_HANDLE service =
        OpenServiceHandle(manager,
                          SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!service) {
        if (manager) {
            CloseServiceHandle(manager);
        }
        return false;
    }

    SERVICE_STATUS_PROCESS status{};
    DWORD bytesNeeded = 0;
    bool stopped = QueryServiceStatusEx(
        service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<LPBYTE>(&status),
        sizeof(status), &bytesNeeded) != FALSE;
    if (stopped && status.dwCurrentState != SERVICE_STOPPED) {
        SERVICE_STATUS legacyStatus{};
        ControlService(service, SERVICE_CONTROL_STOP, &legacyStatus);
        stopped = WaitForServiceState(
            service, SERVICE_STOPPED, 60000);
    }

    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return stopped;
}

int ApplyUpdate(int argc, wchar_t* argv[]) {
    if (argc != 7) {
        Log(L"Invalid updater arguments.");
        return 2;
    }

    wchar_t* end = nullptr;
    const unsigned long processId =
        std::wcstoul(argv[2], &end, 10);
    if (!end || end == argv[2] || *end != L'\0' || processId == 0) {
        Log(L"Invalid service process ID.");
        return 2;
    }

    const std::filesystem::path targetApplication(argv[3]);
    const std::filesystem::path stagedApplication(argv[4]);
    const std::filesystem::path targetUpdater(argv[5]);
    const std::filesystem::path stagedUpdater(argv[6]);
    if (!IsRegularFile(stagedApplication) ||
        !IsRegularFile(stagedUpdater)) {
        Log(L"Staged update files are missing.");
        return 2;
    }

    Log(L"Waiting for the service process to stop.");
    if (!WaitForProcessToExit(static_cast<DWORD>(processId))) {
        StartServiceAndWait();
        return 1;
    }

    std::filesystem::path appBackup;
    std::filesystem::path updaterBackup;
    bool hadApp = false;
    bool hadUpdater = false;
    if (!ReplaceBinary(stagedApplication, targetApplication,
                       appBackup, hadApp)) {
        StartServiceAndWait();
        return 1;
    }
    if (!ReplaceBinary(stagedUpdater, targetUpdater,
                       updaterBackup, hadUpdater)) {
        RestoreBinary(targetApplication, appBackup, hadApp);
        StartServiceAndWait();
        return 1;
    }

    if (!StartServiceAndWait()) {
        StopServiceAndWait();
        RestoreBinary(targetUpdater, updaterBackup, hadUpdater);
        RestoreBinary(targetApplication, appBackup, hadApp);
        StartServiceAndWait();
        Log(L"Update rolled back after service startup failed.");
        return 1;
    }

    Log(L"Update applied and service restarted successfully.");
    return 0;
}

int Run(int argc, wchar_t* argv[]) {
    if (argc == 7 &&
        std::wstring(argv[1]) == L"--apply-update") {
        return ApplyUpdate(argc, argv);
    }
    return 2;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return 2;
    }
    const int result = Run(argc, argv);
    LocalFree(argv);
    return result;
}
