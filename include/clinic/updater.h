#pragma once

#include <filesystem>
#include <string>

namespace clinic {

std::wstring CurrentVersion();

bool CheckLatestRelease(const std::wstring& currentVersion,
                        std::wstring& latestVersion,
                        bool& updateAvailable,
                        std::wstring& error);

bool StageRelease(const std::wstring& version,
                  const std::filesystem::path& stagingRoot,
                  std::filesystem::path& applicationPath,
                  std::filesystem::path& updaterPath,
                  std::wstring& error);

bool LaunchStagedUpdate(const std::filesystem::path& applicationPath,
                        const std::filesystem::path& updaterPath,
                        std::wstring& error);

bool LaunchStagedUpdate(const std::filesystem::path& applicationPath,
                        const std::filesystem::path& updaterPath,
                        const std::filesystem::path& targetApplication,
                        const std::filesystem::path& targetUpdater,
                        std::wstring& error);

} // namespace clinic
