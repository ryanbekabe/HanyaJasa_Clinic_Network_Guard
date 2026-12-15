#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace clinic {

struct Config {
    std::wstring computerLabel;
    std::uint32_t snapshotIntervalSeconds = 5;
    std::uint32_t debounceSeconds = 5;
    std::uint32_t updateCheckIntervalSeconds = 6u * 60u * 60u;
    bool autoUpdateEnabled = true;
    std::uint32_t logMaxSizeBytes = 10u * 1024u * 1024u;
    std::uint32_t rotatedFiles = 10;
    std::filesystem::path logDirectory =
        L"C:\\ProgramData\\ClinicNetworkGuard\\logs";
};

Config LoadConfig(const std::filesystem::path& path);

} // namespace clinic
