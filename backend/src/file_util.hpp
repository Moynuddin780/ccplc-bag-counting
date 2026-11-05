// Small filesystem + time helpers.
#pragma once

#include <ctime>
#include <optional>
#include <string>

namespace ccplc::util {

// Write to a temp file, fsync, then rename: a crash or power cut never leaves a half-written file.
bool writeFileAtomic(const std::string& path, const std::string& content);

std::optional<std::string> readFile(const std::string& path);

bool appendLine(const std::string& path, const std::string& line);  // fsync'd append

std::string isoLocal(std::time_t t);   // 2026-10-05T14:03:11+06:00
std::string dateLocal(std::time_t t);  // 2026-10-05
std::string compactLocal(std::time_t t);  // 20261005-140311
std::string shiftOf(std::time_t t);    // A 06–14, B 14–22, C 22–06 (matches the dashboard)

// rtsp://user:pass@host → rtsp://user:***@host
std::string maskCredentials(const std::string& url);

}  // namespace ccplc::util
