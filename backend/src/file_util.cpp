#include "file_util.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace ccplc::util {

namespace {

bool writeAll(int fd, const std::string& data) {
    size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}

std::tm toLocal(std::time_t t) {
    std::tm tm{};
    localtime_r(&t, &tm);
    return tm;
}

}  // namespace

bool writeFileAtomic(const std::string& path, const std::string& content) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const bool ok = writeAll(fd, content) && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok) {
        ::unlink(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

std::optional<std::string> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool appendLine(const std::string& path, const std::string& line) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const bool ok = writeAll(fd, line + "\n") && ::fsync(fd) == 0;
    ::close(fd);
    return ok;
}

std::string isoLocal(std::time_t t) {
    const std::tm tm = toLocal(t);
    char buf[40];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S%z", &tm);
    std::string s(buf);
    if (s.size() >= 5) s.insert(s.size() - 2, ":");  // +0600 → +06:00
    return s;
}

std::string dateLocal(std::time_t t) {
    const std::tm tm = toLocal(t);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

std::string compactLocal(std::time_t t) {
    const std::tm tm = toLocal(t);
    char buf[20];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

std::string shiftOf(std::time_t t) {
    const int h = toLocal(t).tm_hour;
    if (h >= 6 && h < 14) return "A";
    if (h >= 14 && h < 22) return "B";
    return "C";
}

std::string maskCredentials(const std::string& url) {
    const auto scheme = url.find("://");
    const size_t userStart = scheme == std::string::npos ? 0 : scheme + 3;
    const auto at = url.find('@', userStart);
    if (at == std::string::npos) return url;
    const auto colon = url.find(':', userStart);
    if (colon != std::string::npos && colon < at) return url.substr(0, colon + 1) + "***" + url.substr(at);
    // "secret@host" (no scheme / no user): hide everything before the @
    return url.substr(0, userStart) + "***" + url.substr(at);
}

}  // namespace ccplc::util
