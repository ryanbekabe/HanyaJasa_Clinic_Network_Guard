#pragma once

#include <filesystem>
#include <mutex>
#include <string>

namespace clinic {

class Logger {
public:
    Logger(std::filesystem::path directory,
           unsigned maxSizeBytes,
           unsigned rotatedFiles);

    void Write(const std::wstring& category,
               const std::wstring& jsonFields);

private:
    std::filesystem::path directory_;
    unsigned maxSizeBytes_;
    unsigned rotatedFiles_;
    std::mutex mutex_;

    void RotateIfNeeded();
};

} // namespace clinic
