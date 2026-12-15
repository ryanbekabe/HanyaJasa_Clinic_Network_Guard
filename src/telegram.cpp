#include "clinic/telegram.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>
#include <vector>

namespace {

constexpr wchar_t kTelegramHost[] = L"api.telegram.org";
constexpr std::size_t kMaxTelegramResponse = 1024u * 1024u;
constexpr std::size_t kMaxReportFileBytes = 20u * 1024u * 1024u;
constexpr auto kMinimumSendInterval = std::chrono::seconds(4);

class HttpHandle {
public:
    explicit HttpHandle(HINTERNET value = nullptr) : value_(value) {}
    ~HttpHandle() {
        if (value_) {
            WinHttpCloseHandle(value_);
        }
    }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    HINTERNET Get() const { return value_; }

private:
    HINTERNET value_;
};

std::wstring WindowsError(DWORD error) {
    return L"Windows error " + std::to_wstring(error);
}

bool ToUtf8(const std::wstring& input, std::string& output) {
    if (input.empty()) {
        output.clear();
        return true;
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
        static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return false;
    }
    output.resize(static_cast<std::size_t>(size));
    return WideCharToMultiByte(
               CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
               static_cast<int>(input.size()), output.data(), size,
               nullptr, nullptr) == size;
}

bool FromUtf8(const std::string& input, std::wstring& output) {
    if (input.empty()) {
        output.clear();
        return true;
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, input.data(),
        static_cast<int>(input.size()), nullptr, 0);
    if (size <= 0) {
        return false;
    }
    output.resize(static_cast<std::size_t>(size));
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, input.data(),
               static_cast<int>(input.size()), output.data(), size) == size;
}

std::string UrlEncode(const std::string& value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (unsigned char ch : value) {
        const bool unreserved =
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved) {
            encoded.push_back(static_cast<char>(ch));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[ch >> 4]);
            encoded.push_back(hex[ch & 0x0F]);
        }
    }
    return encoded;
}

bool IsValidBotToken(const std::wstring& token) {
    const std::size_t separator = token.find(L':');
    if (separator == std::wstring::npos || separator == 0 ||
        separator + 1 >= token.size() ||
        token.find(L':', separator + 1) != std::wstring::npos) {
        return false;
    }
    for (wchar_t ch : token) {
        const bool alphaNumeric =
            (ch >= L'A' && ch <= L'Z') ||
            (ch >= L'a' && ch <= L'z') ||
            (ch >= L'0' && ch <= L'9');
        if (!alphaNumeric && ch != L':' && ch != L'_' && ch != L'-') {
            return false;
        }
    }
    return true;
}

std::wstring NewEventId() {
    FILETIME time{};
    GetSystemTimeAsFileTime(&time);
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return std::to_wstring(value.QuadPart);
}

bool ParseBooleanOk(const std::string& response) {
    const std::size_t key = response.find("\"ok\"");
    if (key == std::string::npos) {
        return false;
    }
    const std::size_t colon = response.find(':', key + 4);
    if (colon == std::string::npos) {
        return false;
    }
    const std::size_t value =
        response.find_first_not_of(" \t\r\n", colon + 1);
    return value != std::string::npos &&
           response.compare(value, 4, "true") == 0;
}

unsigned ParseRetryAfter(const std::string& response) {
    const std::size_t key = response.find("\"retry_after\"");
    if (key == std::string::npos) {
        return 0;
    }
    const std::size_t colon = response.find(':', key + 13);
    if (colon == std::string::npos) {
        return 0;
    }
    std::size_t start =
        response.find_first_not_of(" \t\r\n", colon + 1);
    if (start == std::string::npos ||
        response[start] < '0' || response[start] > '9') {
        return 0;
    }
    unsigned long seconds = 0;
    while (start < response.size() &&
           response[start] >= '0' && response[start] <= '9') {
        seconds = seconds * 10u +
                  static_cast<unsigned long>(response[start] - '0');
        if (seconds > 900) {
            return 900;
        }
        ++start;
    }
    return static_cast<unsigned>(seconds);
}

bool PostTelegramRequest(const std::wstring& requestPath,
                         const std::wstring& headers,
                         const std::string& body,
                         DWORD& statusCode,
                         std::string& response,
                         std::wstring& error) {
    if (body.size() > static_cast<std::size_t>(
                          std::numeric_limits<DWORD>::max())) {
        error = L"Telegram request exceeded the supported size limit";
        return false;
    }

    HttpHandle session(WinHttpOpen(
        L"ClinicNetworkGuard/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!session.Get()) {
        error = L"WinHttpOpen failed: " +
                WindowsError(GetLastError());
        return false;
    }
    WinHttpSetTimeouts(session.Get(), 10000, 10000, 15000, 30000);

    HttpHandle connection(WinHttpConnect(
        session.Get(), kTelegramHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection.Get()) {
        error = L"WinHttpConnect failed: " +
                WindowsError(GetLastError());
        return false;
    }

    HttpHandle request(WinHttpOpenRequest(
        connection.Get(), L"POST", requestPath.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE));
    if (!request.Get()) {
        error = L"WinHttpOpenRequest failed: " +
                WindowsError(GetLastError());
        return false;
    }

    if (!WinHttpSendRequest(
            request.Get(), headers.c_str(),
            static_cast<DWORD>(-1L),
            const_cast<char*>(body.data()),
            static_cast<DWORD>(body.size()),
            static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(request.Get(), nullptr)) {
        error = L"Telegram HTTPS request failed: " +
                WindowsError(GetLastError());
        return false;
    }

    statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(
            request.Get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        error = L"Unable to read Telegram HTTP status: " +
                WindowsError(GetLastError());
        return false;
    }

    response.clear();
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.Get(), &available)) {
            error = L"Unable to read Telegram response: " +
                    WindowsError(GetLastError());
            return false;
        }
        if (available == 0) {
            break;
        }
        if (response.size() + available > kMaxTelegramResponse) {
            error = L"Telegram response exceeded the size limit";
            return false;
        }
        const std::size_t oldSize = response.size();
        response.resize(oldSize + available);
        DWORD bytesRead = 0;
        if (!WinHttpReadData(
                request.Get(), response.data() + oldSize,
                available, &bytesRead)) {
            error = L"Unable to read Telegram response: " +
                    WindowsError(GetLastError());
            return false;
        }
        response.resize(oldSize + bytesRead);
    }
    return true;
}

} // namespace

namespace clinic {

TelegramNotifier::TelegramNotifier(const Config& config, Logger& logger)
    : config_(config), logger_(logger) {}

TelegramNotifier::~TelegramNotifier() {
    Stop();
}

bool TelegramNotifier::Start() {
    if (!config_.telegramEnabled) {
        return true;
    }
    if (!config_.telegramCredentialError.empty()) {
        logger_.Write(
            L"TELEGRAM_CONFIG_ERROR",
            L"\"error\":\"" + config_.telegramCredentialError + L"\"");
        return false;
    }
    if (!IsValidBotToken(config_.telegramBotToken) ||
        config_.telegramChatId.empty()) {
        logger_.Write(
            L"TELEGRAM_CONFIG_ERROR",
            L"\"error\":\"Telegram is enabled but bot_token or chat_id is invalid\"");
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::create_directories(
        config_.telegramQueueDirectory, filesystemError);
    if (filesystemError) {
        logger_.Write(
            L"TELEGRAM_QUEUE_ERROR",
            L"\"error\":\"Unable to create Telegram queue directory: " +
                std::to_wstring(filesystemError.value()) + L"\"");
        return false;
    }

    try {
        worker_ = std::thread(&TelegramNotifier::WorkerLoop, this);
    } catch (const std::system_error& error) {
        logger_.Write(
            L"TELEGRAM_WORKER_ERROR",
            L"\"error_code\":" +
                std::to_wstring(error.code().value()));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        started_ = true;
    }
    condition_.notify_one();
    return true;
}

void TelegramNotifier::Submit(const std::wstring& event,
                              const std::wstring& report) {
    if (!config_.telegramEnabled || !started_) {
        return;
    }

    const std::wstring eventId = NewEventId();
    const std::wstring document =
        L"[CLINIC NETWORK GUARD]\nEvent: " + event +
        L"\nEvent ID: " + eventId + L"\n\n" + report;
    std::wstring error;
    if (!QueueMessage(eventId + L".document.pending",
                      document, error)) {
        logger_.Write(
            L"TELEGRAM_QUEUE_ERROR",
            L"\"event_id\":\"" + eventId +
                L"\",\"error\":\"" + error + L"\"");
        return;
    }

    logger_.Write(
        L"TELEGRAM_QUEUED",
        L"\"event_id\":\"" + eventId +
            L"\",\"parts\":1,\"delivery\":\"document\"");
    condition_.notify_one();
}

void TelegramNotifier::Stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
    }
    condition_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    started_ = false;
}

bool TelegramNotifier::QueueMessage(const std::wstring& filename,
                                    const std::wstring& text,
                                    std::wstring& error) const {
    std::string utf8;
    if (!ToUtf8(text, utf8)) {
        error = L"Unable to encode Telegram report as UTF-8";
        return false;
    }

    const std::filesystem::path destination =
        config_.telegramQueueDirectory / filename;
    const std::filesystem::path temporary =
        config_.telegramQueueDirectory / (filename + L".tmp");
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = L"Unable to write queued Telegram report";
        return false;
    }
    output.write(utf8.data(),
                 static_cast<std::streamsize>(utf8.size()));
    output.close();
    if (!output) {
        error = L"Unable to finish queued Telegram report";
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::rename(temporary, destination, filesystemError);
    if (filesystemError) {
        error = L"Unable to commit Telegram queue file: " +
                std::to_wstring(filesystemError.value());
        return false;
    }
    return true;
}

void TelegramNotifier::WorkerLoop() {
    unsigned backoffSeconds = 10;
    auto nextAllowedSend =
        std::chrono::steady_clock::time_point::min();
    while (true) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopRequested_) {
                return;
            }
        }

        std::vector<std::filesystem::path> pending;
        std::error_code filesystemError;
        for (std::filesystem::directory_iterator iterator(
                 config_.telegramQueueDirectory, filesystemError),
             end;
             !filesystemError && iterator != end;
             iterator.increment(filesystemError)) {
            if (iterator->is_regular_file(filesystemError) &&
                iterator->path().extension() == L".pending") {
                pending.push_back(iterator->path());
            }
        }
        if (filesystemError) {
            logger_.Write(
                L"TELEGRAM_QUEUE_ERROR",
                L"\"error\":\"Unable to enumerate Telegram queue: " +
                    std::to_wstring(filesystemError.value()) + L"\"");
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait_for(lock, std::chrono::minutes(1),
                                [this] { return stopRequested_; });
            if (stopRequested_) {
                return;
            }
            continue;
        }

        std::sort(pending.begin(), pending.end());
        if (pending.empty()) {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait_for(lock, std::chrono::seconds(2));
            if (stopRequested_) {
                return;
            }
            continue;
        }

        bool retryLater = false;
        for (const auto& queuedFile : pending) {
            std::string bytes;
            bool readError = false;
            {
                std::ifstream input(queuedFile, std::ios::binary);
                if (!input.is_open()) {
                    logger_.Write(
                        L"TELEGRAM_QUEUE_ERROR",
                        L"\"error\":\"Unable to open queued Telegram report\"");
                    continue;
                }
                bytes.assign(
                    std::istreambuf_iterator<char>(input),
                    std::istreambuf_iterator<char>());
                readError = input.bad();
            }

            std::wstring text;
            if (readError || !FromUtf8(bytes, text)) {
                logger_.Write(
                    L"TELEGRAM_QUEUE_ERROR",
                    L"\"error\":\"Unable to read or decode queued Telegram report\"");
                std::error_code renameError;
                std::filesystem::path failedFile = queuedFile;
                failedFile.replace_extension(L".failed");
                std::filesystem::rename(
                    queuedFile, failedFile, renameError);
                continue;
            }

            const std::wstring queueName =
                queuedFile.filename().wstring();
            const std::wstring documentSuffix = L".document.pending";
            const bool isDocument =
                queueName.size() >= documentSuffix.size() &&
                queueName.compare(
                    queueName.size() - documentSuffix.size(),
                    documentSuffix.size(), documentSuffix) == 0;
            const std::wstring documentName =
                isDocument
                    ? L"ClinicNetworkGuard-" +
                          queueName.substr(
                              0, queueName.size() -
                                     documentSuffix.size()) +
                          L".txt"
                    : L"";

            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait_until(
                    lock, nextAllowedSend,
                    [this] { return stopRequested_; });
                if (stopRequested_) {
                    return;
                }
            }

            unsigned retryAfterSeconds = 0;
            std::wstring error;
            const bool sent =
                isDocument
                    ? SendTelegramDocument(
                          documentName, text,
                          retryAfterSeconds, error)
                    : SendTelegramMessage(
                          text, retryAfterSeconds, error);
            if (sent) {
                std::error_code removeError;
                std::filesystem::remove(queuedFile, removeError);
                if (removeError) {
                    logger_.Write(
                        L"TELEGRAM_QUEUE_ERROR",
                        L"\"error\":\"Message was sent but its queue file could not be removed: " +
                            std::to_wstring(removeError.value()) + L"\"");
                } else {
                    logger_.Write(L"TELEGRAM_SENT", L"");
                }
                nextAllowedSend =
                    std::chrono::steady_clock::now() +
                    kMinimumSendInterval;
                backoffSeconds = 10;
                continue;
            }

            logger_.Write(
                L"TELEGRAM_SEND_ERROR",
                L"\"error\":\"" + error + L"\"");
            const unsigned delay = retryAfterSeconds != 0
                                       ? retryAfterSeconds
                                       : backoffSeconds;
            backoffSeconds =
                std::min(900u, std::max(10u, backoffSeconds * 2u));
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait_for(
                lock, std::chrono::seconds(delay),
                [this] { return stopRequested_; });
            if (stopRequested_) {
                return;
            }
            retryLater = true;
            break;
        }
        if (retryLater) {
            continue;
        }
    }
}

bool TelegramNotifier::SendTelegramMessage(
    const std::wstring& text,
    unsigned& retryAfterSeconds,
    std::wstring& error) const {
    std::string utf8Text;
    std::string utf8ChatId;
    if (!ToUtf8(text, utf8Text) ||
        !ToUtf8(config_.telegramChatId, utf8ChatId)) {
        error = L"Unable to encode Telegram request as UTF-8";
        return false;
    }
    const std::string body =
        "chat_id=" + UrlEncode(utf8ChatId) +
        "&text=" + UrlEncode(utf8Text) +
        "&disable_web_page_preview=true";

    const std::wstring requestPath =
        L"/bot" + config_.telegramBotToken + L"/sendMessage";
    DWORD statusCode = 0;
    std::string response;
    if (!PostTelegramRequest(
            requestPath,
            L"Content-Type: application/x-www-form-urlencoded\r\n",
            body, statusCode, response, error)) {
        return false;
    }

    if (statusCode == 429) {
        retryAfterSeconds = ParseRetryAfter(response);
    }
    if (statusCode != HTTP_STATUS_OK) {
        error = L"Telegram returned HTTP " +
                std::to_wstring(statusCode);
        return false;
    }
    if (!ParseBooleanOk(response)) {
        error = L"Telegram API did not accept the report";
        return false;
    }
    return true;
}

bool TelegramNotifier::SendTelegramDocument(
    const std::wstring& documentName,
    const std::wstring& text,
    unsigned& retryAfterSeconds,
    std::wstring& error) const {
    std::string utf8Text;
    std::string utf8ChatId;
    std::string utf8DocumentName;
    if (!ToUtf8(text, utf8Text) ||
        !ToUtf8(config_.telegramChatId, utf8ChatId) ||
        !ToUtf8(documentName, utf8DocumentName)) {
        error = L"Unable to encode Telegram document as UTF-8";
        return false;
    }
    if (utf8Text.size() > kMaxReportFileBytes ||
        utf8ChatId.find_first_of("\r\n") != std::string::npos ||
        utf8DocumentName.find_first_of("\r\n\"") !=
            std::string::npos) {
        error = L"Telegram document or chat ID is invalid or too large";
        return false;
    }

    std::string boundary =
        "----ClinicNetworkGuard-" +
        std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(GetTickCount64());
    while (utf8Text.find(boundary) != std::string::npos ||
           utf8ChatId.find(boundary) != std::string::npos) {
        boundary.push_back('x');
    }

    std::string body;
    body.reserve(utf8Text.size() + utf8ChatId.size() +
                 utf8DocumentName.size() + 512);
    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n";
    body += utf8ChatId + "\r\n";
    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"document\"; filename=\"" +
            utf8DocumentName + "\"\r\n";
    body += "Content-Type: text/plain; charset=utf-8\r\n\r\n";
    body += utf8Text + "\r\n";
    body += "--" + boundary + "--\r\n";

    std::wstring wideBoundary(boundary.begin(), boundary.end());
    const std::wstring headers =
        L"Content-Type: multipart/form-data; boundary=" +
        wideBoundary + L"\r\n";
    const std::wstring requestPath =
        L"/bot" + config_.telegramBotToken + L"/sendDocument";
    DWORD statusCode = 0;
    std::string response;
    if (!PostTelegramRequest(
            requestPath, headers, body,
            statusCode, response, error)) {
        return false;
    }

    if (statusCode == 429) {
        retryAfterSeconds = ParseRetryAfter(response);
    }
    if (statusCode != HTTP_STATUS_OK) {
        error = L"Telegram returned HTTP " +
                std::to_wstring(statusCode);
        return false;
    }
    if (!ParseBooleanOk(response)) {
        error = L"Telegram API did not accept the report document";
        return false;
    }
    return true;
}

} // namespace clinic
