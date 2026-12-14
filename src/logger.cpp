#include "clinic/logger.h"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <system_error>
#include <utility>

namespace {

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

std::wstring UtcTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _MSC_VER
    gmtime_s(&utc, &time);
#else
    gmtime_r(&time, &utc);
#endif
    wchar_t buffer[32]{};
    std::wcsftime(buffer, 32, L"%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

} // namespace

namespace clinic {

Logger::Logger(std::filesystem::path directory,
               unsigned maxSizeBytes,
               unsigned rotatedFiles)
    : directory_(std::move(directory)),
      maxSizeBytes_(maxSizeBytes),
      rotatedFiles_(rotatedFiles) {
    std::error_code error;
    std::filesystem::create_directories(directory_, error);
}

void Logger::RotateIfNeeded() {
    const std::filesystem::path active =
        directory_ / L"network.log";

    std::error_code error;
    const auto size = std::filesystem::file_size(active, error);
    if (error || size < maxSizeBytes_) {
        return;
    }

    for (unsigned index = rotatedFiles_; index > 0; --index) {
        const std::filesystem::path source =
            index == 1
                ? active
                : directory_ / (L"network.log." +
                                std::to_wstring(index - 1));
        const std::filesystem::path destination =
            directory_ / (L"network.log." + std::to_wstring(index));
        std::filesystem::remove(destination, error);
        if (std::filesystem::exists(source, error)) {
            std::filesystem::rename(source, destination, error);
        }
    }
}

void Logger::Write(const std::wstring& category,
                   const std::wstring& jsonFields) {
    std::lock_guard<std::mutex> lock(mutex_);
    RotateIfNeeded();

    const std::filesystem::path active =
        directory_ / L"network.log";
    std::wofstream stream(active, std::ios::app);
    if (!stream) {
        return;
    }

    stream << L"{\"time\":\"" << JsonEscape(UtcTimestamp())
           << L"\",\"category\":\"" << JsonEscape(category)
           << L"\"";
    if (!jsonFields.empty()) {
        stream << L"," << jsonFields;
    }
    stream << L"}\n";
}

} // namespace clinic
