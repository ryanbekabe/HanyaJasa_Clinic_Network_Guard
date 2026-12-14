#include "clinic/config.h"

#include <cwchar>
#include <windows.h>

namespace {

std::wstring ReadIniValue(const wchar_t* path,
                          const wchar_t* section,
                          const wchar_t* key,
                          const wchar_t* defaultValue) {
    wchar_t buffer[4096]{};
    GetPrivateProfileStringW(section, key, defaultValue,
                             buffer, 4096, path);
    return buffer;
}

std::uint32_t ReadUint(const wchar_t* path,
                       const wchar_t* section,
                       const wchar_t* key,
                       std::uint32_t defaultValue) {
    const std::wstring value =
        ReadIniValue(path, section, key,
                     std::to_wstring(defaultValue).c_str());
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
    return end && end != value.c_str() ? static_cast<std::uint32_t>(parsed)
                                       : defaultValue;
}

} // namespace

namespace clinic {

Config LoadConfig(const std::filesystem::path& path) {
    Config config;
    const std::wstring iniPath = path.wstring();
    const wchar_t* ini = iniPath.c_str();

    config.computerLabel =
        ReadIniValue(ini, L"general", L"computer_label",
                     L"UNKNOWN-COMPUTER");
    config.snapshotIntervalSeconds =
        ReadUint(ini, L"monitor", L"snapshot_interval_seconds", 5);
    config.debounceSeconds =
        ReadUint(ini, L"monitor", L"debounce_seconds", 5);

    const std::wstring logDirectory =
        ReadIniValue(ini, L"logging", L"directory",
                     L"C:\\ProgramData\\ClinicNetworkGuard\\logs");
    if (!logDirectory.empty()) {
        config.logDirectory = logDirectory;
    }

    config.logMaxSizeBytes =
        ReadUint(ini, L"logging", L"max_file_size_mb", 10) *
        1024u * 1024u;
    config.rotatedFiles =
        ReadUint(ini, L"logging", L"rotated_files", 10);

    return config;
}

} // namespace clinic
