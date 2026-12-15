#include "clinic/config.h"
#include "clinic/crypto.h"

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

bool ReadBool(const wchar_t* path,
              const wchar_t* section,
              const wchar_t* key,
              bool defaultValue) {
    const std::wstring value =
        ReadIniValue(path, section, key,
                     defaultValue ? L"true" : L"false");
    if (_wcsicmp(value.c_str(), L"true") == 0 ||
        _wcsicmp(value.c_str(), L"yes") == 0 ||
        value == L"1") {
        return true;
    }
    if (_wcsicmp(value.c_str(), L"false") == 0 ||
        _wcsicmp(value.c_str(), L"no") == 0 ||
        value == L"0") {
        return false;
    }
    return defaultValue;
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
    config.autoUpdateEnabled =
        ReadBool(ini, L"updates", L"enabled", true);
    const std::uint32_t updateCheckHours =
        ReadUint(ini, L"updates", L"check_interval_hours", 6);
    config.updateCheckIntervalSeconds =
        updateCheckHours >= 1 && updateCheckHours <= 168
            ? updateCheckHours * 60u * 60u
            : 6u * 60u * 60u;
    config.telegramEnabled =
        ReadBool(ini, L"telegram", L"enabled", false);
    const std::uint32_t telegramReportIntervalHours =
        ReadUint(ini, L"telegram", L"report_interval_hours", 1);
    config.telegramReportIntervalSeconds =
        telegramReportIntervalHours >= 1 &&
                telegramReportIntervalHours <= 168
            ? telegramReportIntervalHours * 60u * 60u
            : 60u * 60u;
    config.processNetworkActivityEnabled =
        ReadBool(ini, L"process_monitor", L"enabled", false);
    config.processCommandLineEnabled =
        ReadBool(ini, L"process_monitor", L"include_command_line", false);
    const std::uint32_t processSamplesPerReport =
        ReadUint(ini, L"process_monitor", L"samples_per_report", 1);
    config.processSamplesPerReport =
        processSamplesPerReport >= 1 && processSamplesPerReport <= 10
            ? processSamplesPerReport
            : 1;
    config.telegramIncludeProcessCommandLine =
        ReadBool(ini, L"telegram", L"include_process_command_line", false);
    const std::wstring configuredBotToken =
        ReadIniValue(ini, L"telegram", L"bot_token", L"");
    const std::wstring configuredChatId =
        ReadIniValue(ini, L"telegram", L"chat_id", L"");
    std::wstring decryptError;
    if (!DecryptConfigSecret(
            configuredBotToken, config.telegramBotToken, decryptError) ||
        !DecryptConfigSecret(
            configuredChatId, config.telegramChatId, decryptError)) {
        config.telegramCredentialError =
            L"Unable to decrypt Telegram credentials. Encrypt them on this "
            L"computer and verify the config.ini values.";
        config.telegramBotToken.clear();
        config.telegramChatId.clear();
    }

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
