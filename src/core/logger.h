#pragma once

#include <functional>
#include <mutex>
#include <string>

namespace xbox_isdbc {

enum class LogLevel : int {
    Error = 0,
    Warn  = 1,
    Info  = 2,
    Debug = 3,
};

class Logger {
public:
    using Callback = std::function<void(LogLevel, const std::string&)>;

    static Logger& Instance();

    void SetLevel(LogLevel level);
    LogLevel GetLevel() const;

    void SetLogFile(const std::wstring& path);
    void SetDebugOutput(bool enabled);
    void SetCallback(Callback cb);

    void Log(LogLevel level, const char* tag, const char* fmt, ...);

private:
    Logger() = default;
    ~Logger();

    mutable std::mutex mutex_;
    LogLevel level_ = LogLevel::Info;
    bool debug_output_ = true;
    std::wstring log_file_path_;
    void* file_handle_ = nullptr; // HANDLE
    Callback callback_;
};

#define XBOX_LOG_ERR(tag, ...)   ::xbox_isdbc::Logger::Instance().Log(::xbox_isdbc::LogLevel::Error, tag, __VA_ARGS__)
#define XBOX_LOG_WARN(tag, ...)  ::xbox_isdbc::Logger::Instance().Log(::xbox_isdbc::LogLevel::Warn,  tag, __VA_ARGS__)
#define XBOX_LOG_INFO(tag, ...)  ::xbox_isdbc::Logger::Instance().Log(::xbox_isdbc::LogLevel::Info,  tag, __VA_ARGS__)
#define XBOX_LOG_DBG(tag, ...)   ::xbox_isdbc::Logger::Instance().Log(::xbox_isdbc::LogLevel::Debug, tag, __VA_ARGS__)

} // namespace xbox_isdbc
