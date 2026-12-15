#pragma once

#include "clinic/config.h"
#include "clinic/logger.h"

#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace clinic {

class TelegramNotifier {
public:
    TelegramNotifier(const Config& config, Logger& logger);
    ~TelegramNotifier();

    TelegramNotifier(const TelegramNotifier&) = delete;
    TelegramNotifier& operator=(const TelegramNotifier&) = delete;

    bool Start();
    void Submit(const std::wstring& event,
                const std::wstring& report);
    void Stop();

private:
    Config config_;
    Logger& logger_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::thread worker_;
    bool stopRequested_ = false;
    bool started_ = false;

    void WorkerLoop();
    bool SendTelegramMessage(const std::wstring& text,
                             unsigned& retryAfterSeconds,
                             std::wstring& error) const;
    bool SendTelegramDocument(const std::wstring& documentName,
                              const std::wstring& text,
                              unsigned& retryAfterSeconds,
                              std::wstring& error) const;
    bool QueueMessage(const std::wstring& filename,
                      const std::wstring& text,
                      std::wstring& error) const;
};

} // namespace clinic
