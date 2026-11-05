// Thread-safe, timestamped logging to stdout/stderr (collected by `docker logs` / journald).
#pragma once

#include <atomic>
#include <chrono>
#include <ctime>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>

namespace ccplc::log {

enum class Level { Debug = 0, Info = 1, Warn = 2, Error = 3 };

inline std::atomic<int>& threshold() {
    static std::atomic<int> value{static_cast<int>(Level::Info)};
    return value;
}

inline void setLevel(const std::string& name) {
    if (name == "debug") threshold() = static_cast<int>(Level::Debug);
    else if (name == "warn") threshold() = static_cast<int>(Level::Warn);
    else if (name == "error") threshold() = static_cast<int>(Level::Error);
    else threshold() = static_cast<int>(Level::Info);
}

inline bool enabled(Level level) { return static_cast<int>(level) >= threshold().load(); }

inline void write(Level level, const std::string& tag, const std::string& msg) {
    static const char* kNames[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);

    std::ostringstream line;
    line << stamp << '.' << (ms < 100 ? (ms < 10 ? "00" : "0") : "") << ms << ' ' << kNames[static_cast<int>(level)]
         << " [" << tag << "] " << msg << '\n';

    static std::mutex mu;
    std::lock_guard<std::mutex> lock(mu);
    std::ostream& out = level >= Level::Warn ? std::cerr : std::cout;
    out << line.str();
    out.flush();
}

}  // namespace ccplc::log

#define CCPLC_LOG(level, tag, expr)                              \
    do {                                                         \
        if (::ccplc::log::enabled(level)) {                      \
            std::ostringstream ccplc_log_stream_;                \
            ccplc_log_stream_ << expr;                           \
            ::ccplc::log::write(level, tag, ccplc_log_stream_.str()); \
        }                                                        \
    } while (0)

#define LOG_DEBUG(tag, expr) CCPLC_LOG(::ccplc::log::Level::Debug, tag, expr)
#define LOG_INFO(tag, expr) CCPLC_LOG(::ccplc::log::Level::Info, tag, expr)
#define LOG_WARN(tag, expr) CCPLC_LOG(::ccplc::log::Level::Warn, tag, expr)
#define LOG_ERROR(tag, expr) CCPLC_LOG(::ccplc::log::Level::Error, tag, expr)
