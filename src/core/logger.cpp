#include "core/logger.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <vector>

namespace xbox_isdbc {

namespace {

const char* LevelStr(LogLevel level) {
    switch (level) {
    case LogLevel::Error: return "ERR";
    case LogLevel::Warn:  return "WRN";
    case LogLevel::Info:  return "INF";
    case LogLevel::Debug: return "DBG";
    }
    return "LOG";
}

} // namespace

Logger& Logger::Instance() {
    static Logger inst;
    return inst;
}

Logger::~Logger() {
    if (file_handle_ && file_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(file_handle_));
        file_handle_ = nullptr;
    }
}

void Logger::SetLevel(LogLevel level) {
    std::lock_guard<std::mutex> lock(mutex_);
    level_ = level;
}

LogLevel Logger::GetLevel() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return level_;
}

void Logger::SetLogFile(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_handle_ && file_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(file_handle_));
        file_handle_ = nullptr;
    }
    log_file_path_ = path;
    if (!path.empty()) {
        HANDLE h = CreateFileW(
            path.c_str(),
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            file_handle_ = h;
        }
    }
}

void Logger::SetDebugOutput(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    debug_output_ = enabled;
}

void Logger::SetCallback(Callback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(cb);
}

void Logger::Log(LogLevel level, const char* tag, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(level) > static_cast<int>(level_)) {
        return;
    }

    char msg_buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char line_buf[1280];
    int n = std::snprintf(
        line_buf, sizeof(line_buf),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u [%s] [%s] %s\r\n",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        LevelStr(level), tag ? tag : "core", msg_buf);
    if (n <= 0) {
        return;
    }

    if (debug_output_) {
        OutputDebugStringA(line_buf);
    }

    if (file_handle_ && file_handle_ != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(static_cast<HANDLE>(file_handle_), line_buf, static_cast<DWORD>(n), &written, nullptr);
    }

    if (callback_) {
        // Strip trailing \r\n for callback consumers
        std::string s(line_buf, static_cast<size_t>(n));
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
            s.pop_back();
        }
        callback_(level, s);
    }
}

} // namespace xbox_isdbc
