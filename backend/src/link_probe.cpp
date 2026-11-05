#include "link_probe.hpp"

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>

namespace ccplc::net {

Link probeLink(const std::string& url, int timeoutMs) {
    Link link;
    // rtsp://[user[:password]@]host[:port][/path][?query]
    const size_t scheme = url.find("://");
    std::string authority = url.substr(scheme == std::string::npos ? 0 : scheme + 3);
    authority = authority.substr(0, authority.find_first_of("/?"));
    if (const size_t at = authority.rfind('@'); at != std::string::npos) authority = authority.substr(at + 1);
    std::string host = authority, port = "554";
    if (!authority.empty() && authority[0] == '[') {  // [IPv6]:port
        const size_t close = authority.find(']');
        host = authority.substr(1, close == std::string::npos ? std::string::npos : close - 1);
        if (close != std::string::npos && close + 2 < authority.size() && authority[close + 1] == ':') port = authority.substr(close + 2);
    } else if (const size_t colon = authority.rfind(':'); colon != std::string::npos) {
        host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
    }
    const std::string endpoint = host + ":" + port;

    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (host.empty() || getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        link.problem = "cannot resolve the camera address '" + host + "' (check the IP in the URL)";
        return link;
    }
    const auto t0 = std::chrono::steady_clock::now();
    int lastErr = ETIMEDOUT;
    for (addrinfo* ai = res; ai && link.rttMs < 0; ai = ai->ai_next) {
        const int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int err = connect(fd, ai->ai_addr, ai->ai_addrlen) == 0 ? 0 : errno;
        if (err == EINPROGRESS) {
            pollfd pfd{fd, POLLOUT, 0};
            if (poll(&pfd, 1, timeoutMs) == 1) {
                socklen_t len = sizeof err;
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) err = errno;
            } else {
                err = ETIMEDOUT;
            }
        }
        close(fd);
        if (err == 0) {
            link.rttMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - t0).count());
        } else {
            lastErr = err;
        }
    }
    freeaddrinfo(res);
    if (link.rttMs < 0) {
        link.problem = lastErr == ECONNREFUSED
                           ? "camera at " + endpoint + " refuses RTSP connections (wrong port, or RTSP is disabled on the camera)"
                           : "camera at " + endpoint + " does not answer (power, cable, IP address or network)";
    }
    return link;
}

std::string slowLinkNote(int rttMs) {
    char buf[32];
    std::snprintf(buf, sizeof buf, rttMs >= 1000 ? "%.1f s" : "%.0f ms", rttMs >= 1000 ? rttMs / 1000.0 : rttMs * 1.0);
    return std::string("slow network link to this camera: ") + buf +
           " round trip (a wired camera answers in < 20 ms) — check its Wi-Fi / mesh / switch connection";
}

}  // namespace ccplc::net
