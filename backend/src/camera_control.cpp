#include "camera_control.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>

#include "crypto.hpp"
#include "httplib.h"
#include "log.hpp"
#include "xml_lite.hpp"

using nlohmann::json;

namespace ccplc::camctl {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string percentDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

int toInt(const std::string& s, int fallback = 0) {
    try {
        return s.empty() ? fallback : static_cast<int>(std::stod(s));
    } catch (...) {
        return fallback;
    }
}

std::string normCodec(std::string c) {
    const std::string l = lower(c);
    if (l.find("265") != std::string::npos || l.find("hevc") != std::string::npos) return "H265";
    if (l.find("264") != std::string::npos) return "H264";
    if (l.find("jpeg") != std::string::npos || l.find("mjpg") != std::string::npos) return "MJPEG";
    return c;
}

// ---------------------------------------------------------------- HTTP with digest / basic auth
struct Resp {
    int status = 0;
    std::string body, error;
};

class Http {
public:
    Http(std::string host, int port, std::string user, std::string password, int timeoutMs)
        : user_(std::move(user)), password_(std::move(password)), cli_(host, port) {
        const auto sec = timeoutMs / 1000, usec = (timeoutMs % 1000) * 1000;
        cli_.set_connection_timeout(sec, usec);
        cli_.set_read_timeout(sec, usec);
        cli_.set_write_timeout(sec, usec);
        cli_.set_keep_alive(true);
    }

    Resp request(const std::string& method, const std::string& path, const std::string& body = "",
                 const std::string& contentType = "") {
        Resp r = send(method, path, body, contentType);
        if (r.status == 401 && !lastChallenge_.empty()) {  // (re)authenticate once: new or stale nonce
            challenge_ = lastChallenge_;
            nc_ = 0;
            r = send(method, path, body, contentType);
        }
        return r;
    }

private:
    Resp send(const std::string& method, const std::string& path, const std::string& body, const std::string& contentType) {
        httplib::Headers headers;
        if (!challenge_.empty()) {
            if (lower(challenge_).rfind("basic", 0) == 0) {
                headers.emplace("Authorization", "Basic " + crypto::base64(user_ + ":" + password_));
            } else {
                const std::string cnonce = crypto::md5Hex(crypto::base64(crypto::randomBytes(12))).substr(0, 16);
                headers.emplace("Authorization", digestAuthorization(challenge_, method, path, user_, password_, ++nc_, cnonce));
            }
        }
        httplib::Result res = method == "GET"   ? cli_.Get(path, headers)
                              : method == "PUT" ? cli_.Put(path, headers, body, contentType)
                                                : cli_.Post(path, headers, body, contentType);
        Resp r;
        if (!res) {
            r.error = httplib::to_string(res.error());
            return r;
        }
        r.status = res->status;
        r.body = res->body;
        lastChallenge_.clear();
        if (r.status == 401) {  // prefer Digest over Basic when the camera offers both
            for (auto [it, end] = res->headers.equal_range("WWW-Authenticate"); it != end; ++it) {
                if (lower(it->second).rfind("digest", 0) == 0) lastChallenge_ = it->second;
                else if (lastChallenge_.empty() && lower(it->second).rfind("basic", 0) == 0) lastChallenge_ = it->second;
            }
            if (lastChallenge_ == challenge_ && !challenge_.empty() && lower(challenge_).find("stale=true") == std::string::npos) {
                lastChallenge_.clear();  // same challenge refused again: wrong credentials, do not loop
            }
        }
        return r;
    }

    std::string user_, password_;
    httplib::Client cli_;
    std::string challenge_, lastChallenge_;
    int nc_ = 0;
};

// Splits "http://host:port/path" → port (or `fallbackPort` when absent / https) and path.
std::pair<int, std::string> splitXAddr(const std::string& xaddr, int fallbackPort) {
    const size_t scheme = xaddr.find("://");
    if (scheme == std::string::npos) return {fallbackPort, xaddr.empty() || xaddr[0] != '/' ? "/" + xaddr : xaddr};
    const bool https = lower(xaddr.substr(0, scheme)) == "https";
    const size_t slash = xaddr.find('/', scheme + 3);
    const std::string authority = xaddr.substr(scheme + 3, slash == std::string::npos ? std::string::npos : slash - scheme - 3);
    const std::string path = slash == std::string::npos ? "/" : xaddr.substr(slash);
    int port = fallbackPort;
    if (!https) {
        const size_t colon = authority.rfind(':');
        if (colon != std::string::npos && authority.find(']') == std::string::npos) port = toInt(authority.substr(colon + 1), fallbackPort);
    }
    return {port, path};
}

std::string stripCredentials(const std::string& uri) {
    const size_t scheme = uri.find("://");
    if (scheme == std::string::npos) return uri;
    const size_t at = uri.find('@', scheme + 3), slash = uri.find('/', scheme + 3);
    if (at == std::string::npos || (slash != std::string::npos && at > slash)) return uri;
    return uri.substr(0, scheme + 3) + uri.substr(at + 1);
}

std::vector<Resolution> resolutionsIn(const std::string& x) {
    std::vector<Resolution> out;
    for (const auto& r : xml::all(x, "ResolutionsAvailable")) {
        const Resolution res{toInt(xml::text(r, "Width")), toInt(xml::text(r, "Height"))};
        if (res.width <= 0 || res.height <= 0) continue;
        if (std::none_of(out.begin(), out.end(), [&](const Resolution& o) { return o.width == res.width && o.height == res.height; })) {
            out.push_back(res);
        }
    }
    std::sort(out.begin(), out.end(), [](const Resolution& a, const Resolution& b) { return a.width * a.height > b.width * b.height; });
    return out;
}

// Which protocol each camera spoke last time: skips the ISAPI probe on ONVIF cameras.
std::mutex g_protoMu;
std::map<std::string, std::string> g_proto;

void rememberProtocol(const std::string& host, const std::string& proto) {
    std::lock_guard<std::mutex> lock(g_protoMu);
    g_proto[host] = proto;
}

std::string knownProtocol(const std::string& host) {
    std::lock_guard<std::mutex> lock(g_protoMu);
    const auto it = g_proto.find(host);
    return it == g_proto.end() ? "" : it->second;
}

const char* kIdFor[] = {"main", "sub", "third"};

// ---------------------------------------------------------------- Hikvision ISAPI
class Isapi {
public:
    Isapi(const Target& t, int timeoutMs) : t_(t), http_(t.host, t.httpPort, t.user, t.password, timeoutMs) {}

    // 1 = ISAPI camera, 0 = not ISAPI, -1 = ISAPI but refused (error set)
    int detect(CameraInfo& info) {
        const Resp r = http_.request("GET", "/ISAPI/System/deviceInfo");
        if (!r.error.empty()) {
            info.error = "the camera's web service (port " + std::to_string(t_.httpPort) + ") does not answer: " + r.error;
            return -2;
        }
        if (r.status == 401 && r.body.find("ISAPI") != std::string::npos) {
            info.protocol = "isapi";
            info.error = "Hikvision ISAPI refused the user name / password from the RTSP URL";
            return -1;
        }
        if (r.status != 200 || xml::findStart(r.body, "DeviceInfo") == std::string::npos) return 0;
        info.protocol = "isapi";
        info.vendor = xml::text(r.body, "manufacturer");
        if (info.vendor.empty()) info.vendor = "Hikvision";
        info.model = xml::text(r.body, "model");
        return 1;
    }

    static std::string channelPath(int id) { return "/ISAPI/Streaming/channels/" + std::to_string(id); }

    void readStreams(CameraInfo& info) {
        for (int k = 0; k < 2; ++k) {
            const int id = t_.isapiChannel * 100 + k + 1;
            const Resp r = http_.request("GET", channelPath(id));
            if (r.status != 200) continue;
            StreamInfo s;
            s.id = kIdFor[k];
            s.name = "channel " + std::to_string(id);
            s.token = std::to_string(id);
            s.codec = normCodec(xml::text(r.body, "videoCodecType"));
            s.width = toInt(xml::text(r.body, "videoResolutionWidth"));
            s.height = toInt(xml::text(r.body, "videoResolutionHeight"));
            s.fps = toInt(xml::text(r.body, "maxFrameRate")) / 100.0;
            const std::string quality = xml::text(r.body, "videoQualityControlType");
            s.bitrateKbps = toInt(xml::text(r.body, lower(quality) == "cbr" ? "constantBitRate" : "vbrUpperCap"));
            const Resp caps = http_.request("GET", channelPath(id) + "/capabilities");
            if (caps.status == 200) s.resolutions = isapiResolutions(caps.body);
            s.uri = "rtsp://" + t_.host + ":554/Streaming/Channels/" + std::to_string(id);
            info.streams.push_back(s);
        }
        info.ok = !info.streams.empty();
        if (!info.ok) info.error = "the camera did not report its streams (ISAPI channel " + std::to_string(t_.isapiChannel) + "01)";
    }

    SetResult setResolution(const std::string& stream, int w, int h) {
        SetResult out;
        const int id = t_.isapiChannel * 100 + (stream == "sub" ? 2 : 1);
        Resp r = http_.request("GET", channelPath(id));
        if (r.status != 200) return {false, 502, "could not read the camera's " + stream + " stream settings (HTTP " + std::to_string(r.status) + ")", ""};
        std::string body = r.body;
        if (!xml::setText(body, "videoResolutionWidth", std::to_string(w)) || !xml::setText(body, "videoResolutionHeight", std::to_string(h))) {
            return {false, 502, "the camera's stream settings have no resolution field", ""};
        }
        r = http_.request("PUT", channelPath(id), body, "application/xml");
        const int code = toInt(xml::text(r.body, "statusCode"), -1);
        if (r.status == 200 && (code == 1 || code == -1)) return {true, 200, "", "the camera restarts this stream with the new resolution"};
        if (code == 7) return {true, 200, "", "the camera needs a reboot to apply it"};
        std::string why = xml::text(r.body, "subStatusCode");
        if (why.empty()) why = xml::text(r.body, "statusString");
        return {false, 502, "the camera refused the change (HTTP " + std::to_string(r.status) + (why.empty() ? "" : ", " + why) + ")", ""};
    }

private:
    Target t_;
    Http http_;
};

// ---------------------------------------------------------------- ONVIF
class Onvif {
public:
    Onvif(const Target& t, int timeoutMs) : t_(t), timeoutMs_(timeoutMs) {}

    bool connect(CameraInfo& info) {
        const std::string dev = "/onvif/device_service";
        // The WS-Security timestamp must match the camera's clock: learn the offset first (no auth needed).
        const Resp time = call(t_.httpPort, dev, R"(<GetSystemDateAndTime xmlns="http://www.onvif.org/ver10/device/wsdl"/>)", false);
        if (!time.error.empty()) {
            info.error = "the camera's web service (port " + std::to_string(t_.httpPort) + ") does not answer: " + time.error;
            return false;
        }
        if (time.status != 200) {
            info.error = time.body.find("ONVIF") != std::string::npos && lower(time.body).find("disabled") != std::string::npos
                             ? "ONVIF is disabled on this camera — enable it in the camera's network settings"
                             : "the camera supports neither Hikvision ISAPI nor ONVIF (HTTP " + std::to_string(time.status) + ")";
            return false;
        }
        const std::string utc = xml::first(time.body, "UTCDateTime");
        if (!utc.empty()) {
            std::tm tm{};
            tm.tm_year = toInt(xml::text(utc, "Year")) - 1900;
            tm.tm_mon = toInt(xml::text(utc, "Month")) - 1;
            tm.tm_mday = toInt(xml::text(utc, "Day"));
            tm.tm_hour = toInt(xml::text(utc, "Hour"));
            tm.tm_min = toInt(xml::text(utc, "Minute"));
            tm.tm_sec = toInt(xml::text(utc, "Second"));
            if (tm.tm_year > 100) clockOffset_ = static_cast<long>(timegm(&tm) - std::time(nullptr));
        }

        const Resp svc = call(t_.httpPort, dev,
                              R"(<GetServices xmlns="http://www.onvif.org/ver10/device/wsdl"><IncludeCapability>false</IncludeCapability></GetServices>)");
        if (const std::string fault = faultOf(svc); !fault.empty()) {
            info.error = fault;
            return false;
        }
        for (const auto& s : xml::all(svc.body, "Service")) {
            const std::string ns = xml::text(s, "Namespace"), addr = xml::text(s, "XAddr");
            if (ns.find("ver20/media/wsdl") != std::string::npos) media2_ = splitXAddr(addr, t_.httpPort);
            else if (ns.find("ver10/media/wsdl") != std::string::npos) media1_ = splitXAddr(addr, t_.httpPort);
        }
        if (media1_.second.empty() && media2_.second.empty()) {  // older cameras: GetCapabilities
            const Resp caps = call(t_.httpPort, dev,
                                   R"(<GetCapabilities xmlns="http://www.onvif.org/ver10/device/wsdl"><Category>Media</Category></GetCapabilities>)");
            const std::string media = xml::first(caps.body, "Media");
            if (!media.empty()) media1_ = splitXAddr(xml::text(media, "XAddr"), t_.httpPort);
        }
        if (media1_.second.empty() && media2_.second.empty()) {
            info.error = "the camera has no ONVIF media service";
            return false;
        }
        const Resp di = call(t_.httpPort, dev, R"(<GetDeviceInformation xmlns="http://www.onvif.org/ver10/device/wsdl"/>)");
        info.protocol = "onvif";
        info.vendor = xml::text(di.body, "Manufacturer");
        info.model = xml::text(di.body, "Model");
        return true;
    }

    void readStreams(CameraInfo& info) {
        if (!media2_.second.empty()) readMedia2(info);
        if (info.streams.empty() && !media1_.second.empty()) readMedia1(info);
        info.ok = !info.streams.empty();
        if (!info.ok && info.error.empty()) info.error = "the camera reported no video encoder profiles";
    }

    SetResult setResolution(const std::string& stream, int w, int h) {
        CameraInfo info;
        readStreams(info);
        const auto it = std::find_if(info.streams.begin(), info.streams.end(), [&](const StreamInfo& s) { return s.id == stream; });
        if (it == info.streams.end()) return {false, 404, "the camera has no " + stream + " stream", ""};
        return usedMedia2_ ? setMedia2(it->encoderToken, w, h) : setMedia1(it->encoderToken, w, h);
    }

private:
    static constexpr const char* kTT = "http://www.onvif.org/ver10/schema";

    Resp call(int port, const std::string& path, const std::string& body, bool auth = true) {
        auto& http = clients_[port];
        if (!http) http = std::make_unique<Http>(t_.host, port, t_.user, t_.password, timeoutMs_);
        std::string header;
        if (auth && !t_.user.empty()) {
            const auto nonce = crypto::randomBytes(16);
            char created[32];
            const std::time_t now = std::time(nullptr) + clockOffset_;
            std::tm tm{};
            gmtime_r(&now, &tm);
            std::strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", &tm);
            header = std::string(R"(<s:Header><Security s:mustUnderstand="1" xmlns="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"><UsernameToken><Username>)") +
                     xml::escape(t_.user) +
                     R"(</Username><Password Type="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-username-token-profile-1.0#PasswordDigest">)" +
                     wsseDigest(nonce, created, t_.password) +
                     R"(</Password><Nonce EncodingType="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-soap-message-security-1.0#Base64Binary">)" +
                     crypto::base64(nonce) +
                     R"(</Nonce><Created xmlns="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd">)" +
                     created + "</Created></UsernameToken></Security></s:Header>";
        }
        const std::string envelope = R"(<?xml version="1.0" encoding="UTF-8"?><s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope">)" +
                                     header + "<s:Body>" + body + "</s:Body></s:Envelope>";
        return http->request("POST", path, envelope, "application/soap+xml; charset=utf-8");
    }

    static std::string faultOf(const Resp& r) {
        if (!r.error.empty()) return "the camera did not answer: " + r.error;
        if (r.status == 200) return "";
        const std::string reason = xml::text(r.body, "Text");
        const std::string l = lower(r.body);
        if (r.status == 401 || l.find("notauthorized") != std::string::npos || l.find("not authorized") != std::string::npos ||
            l.find("failedauthentication") != std::string::npos) {
            return "ONVIF refused the user name / password from the RTSP URL (check them, and the camera's clock)";
        }
        return "the camera answered HTTP " + std::to_string(r.status) + (reason.empty() ? "" : ": " + reason);
    }

    void readMedia2(CameraInfo& info) {
        const auto [port, path] = media2_;
        const Resp pr = call(port, path, R"(<GetProfiles xmlns="http://www.onvif.org/ver20/media/wsdl"><Type>VideoEncoder</Type></GetProfiles>)");
        if (const std::string f = faultOf(pr); !f.empty()) {
            info.error = f;
            return;
        }
        for (const auto& p : xml::all(pr.body, "Profiles")) {
            const std::string enc = xml::first(p, "VideoEncoder");
            if (enc.empty() || info.streams.size() >= 3) continue;
            StreamInfo s;
            s.id = kIdFor[info.streams.size()];
            s.token = xml::attr(p, "token");
            s.name = xml::text(p, "Name");
            s.encoderToken = xml::attr(enc, "token");
            const std::string encoding = xml::text(enc, "Encoding");
            s.codec = normCodec(encoding);
            s.width = toInt(xml::text(enc, "Width"));
            s.height = toInt(xml::text(enc, "Height"));
            s.fps = toInt(xml::text(enc, "FrameRateLimit"));
            s.bitrateKbps = toInt(xml::text(enc, "BitrateLimit"));
            const Resp op = call(port, path,
                                 R"(<GetVideoEncoderConfigurationOptions xmlns="http://www.onvif.org/ver20/media/wsdl"><ConfigurationToken>)" +
                                     xml::escape(s.encoderToken) + "</ConfigurationToken><ProfileToken>" + xml::escape(s.token) +
                                     "</ProfileToken></GetVideoEncoderConfigurationOptions>");
            std::string chosen;
            for (const auto& o : xml::all(op.body, "Options")) {
                if (chosen.empty() || lower(xml::text(o, "Encoding")) == lower(encoding)) chosen = o;
                if (lower(xml::text(o, "Encoding")) == lower(encoding)) break;
            }
            s.resolutions = resolutionsIn(chosen);
            const Resp su = call(port, path, R"(<GetStreamUri xmlns="http://www.onvif.org/ver20/media/wsdl"><Protocol>RtspUnicast</Protocol><ProfileToken>)" +
                                                 xml::escape(s.token) + "</ProfileToken></GetStreamUri>");
            s.uri = stripCredentials(xml::text(su.body, "Uri"));
            info.streams.push_back(s);
        }
        usedMedia2_ = !info.streams.empty();
    }

    void readMedia1(CameraInfo& info) {
        const auto [port, path] = media1_;
        const Resp pr = call(port, path, R"(<GetProfiles xmlns="http://www.onvif.org/ver10/media/wsdl"/>)");
        if (const std::string f = faultOf(pr); !f.empty()) {
            info.error = f;
            return;
        }
        for (const auto& p : xml::all(pr.body, "Profiles")) {
            const std::string enc = xml::first(p, "VideoEncoderConfiguration");
            if (enc.empty() || info.streams.size() >= 3) continue;
            StreamInfo s;
            s.id = kIdFor[info.streams.size()];
            s.token = xml::attr(p, "token");
            s.name = xml::text(p, "Name");
            s.encoderToken = xml::attr(enc, "token");
            s.codec = normCodec(xml::text(enc, "Encoding"));
            s.width = toInt(xml::text(enc, "Width"));
            s.height = toInt(xml::text(enc, "Height"));
            s.fps = toInt(xml::text(enc, "FrameRateLimit"));
            s.bitrateKbps = toInt(xml::text(enc, "BitrateLimit"));
            const Resp op = call(port, path,
                                 R"(<GetVideoEncoderConfigurationOptions xmlns="http://www.onvif.org/ver10/media/wsdl"><ConfigurationToken>)" +
                                     xml::escape(s.encoderToken) + "</ConfigurationToken><ProfileToken>" + xml::escape(s.token) +
                                     "</ProfileToken></GetVideoEncoderConfigurationOptions>");
            const std::string block = xml::first(op.body, s.codec == "MJPEG" ? "JPEG" : s.codec == "H265" ? "H265" : "H264");
            s.resolutions = resolutionsIn(block.empty() ? op.body : block);
            const Resp su = call(port, path,
                                 R"(<GetStreamUri xmlns="http://www.onvif.org/ver10/media/wsdl"><StreamSetup><Stream xmlns="http://www.onvif.org/ver10/schema">RTP-Unicast</Stream><Transport xmlns="http://www.onvif.org/ver10/schema"><Protocol>RTSP</Protocol></Transport></StreamSetup><ProfileToken>)" +
                                     xml::escape(s.token) + "</ProfileToken></GetStreamUri>");
            s.uri = stripCredentials(xml::text(su.body, "Uri"));
            info.streams.push_back(s);
        }
    }

    static std::string tt(const std::string& name, const std::string& value) {
        return "<tt:" + name + ">" + xml::escape(value) + "</tt:" + name + ">";
    }

    static std::string multicast(const std::string& cfg) {
        const std::string m = xml::first(cfg, "Multicast");
        if (m.empty()) return "";
        const std::string addr = xml::first(m, "Address");
        std::string out = "<tt:Multicast><tt:Address>" + tt("Type", xml::text(addr, "Type"));
        const std::string v4 = xml::text(addr, "IPv4Address"), v6 = xml::text(addr, "IPv6Address");
        if (!v4.empty() || v6.empty()) out += tt("IPv4Address", v4.empty() ? "0.0.0.0" : v4);
        if (!v6.empty()) out += tt("IPv6Address", v6);
        out += "</tt:Address>" + tt("Port", xml::text(m, "Port")) + tt("TTL", xml::text(m, "TTL")) +
               tt("AutoStart", xml::text(m, "AutoStart")) + "</tt:Multicast>";
        return out;
    }

    SetResult finish(const Resp& r) {
        if (const std::string f = faultOf(r); !f.empty()) return {false, 502, "the camera refused the change — " + f, ""};
        return {true, 200, "", "the camera restarts this stream with the new resolution"};
    }

    SetResult setMedia2(const std::string& token, int w, int h) {
        const auto [port, path] = media2_;
        const Resp g = call(port, path, R"(<GetVideoEncoderConfigurations xmlns="http://www.onvif.org/ver20/media/wsdl"><ConfigurationToken>)" +
                                            xml::escape(token) + "</ConfigurationToken></GetVideoEncoderConfigurations>");
        const std::string cfg = xml::first(g.body, "Configurations");
        if (cfg.empty()) return {false, 502, "could not read the encoder configuration — " + faultOf(g), ""};
        std::string attrs = " token=\"" + xml::escape(token) + "\"";
        for (const char* a : {"GovLength", "Profile"}) {
            const std::string v = xml::attr(cfg, a);
            if (!v.empty()) attrs += std::string(" ") + a + "=\"" + xml::escape(v) + "\"";
        }
        std::string body = std::string(R"(<SetVideoEncoderConfiguration xmlns="http://www.onvif.org/ver20/media/wsdl" xmlns:tt=")") + kTT +
                           "\"><Configuration" + attrs + ">" + tt("Name", xml::text(cfg, "Name")) + tt("UseCount", xml::text(cfg, "UseCount")) +
                           tt("Encoding", xml::text(cfg, "Encoding")) + "<tt:Resolution>" + tt("Width", std::to_string(w)) +
                           tt("Height", std::to_string(h)) + "</tt:Resolution>";
        const std::string rc = xml::first(cfg, "RateControl");
        if (!rc.empty()) {
            const std::string cbr = xml::attr(rc, "ConstantBitRate");
            body += "<tt:RateControl" + (cbr.empty() ? std::string() : " ConstantBitRate=\"" + cbr + "\"") + ">" +
                    tt("FrameRateLimit", xml::text(rc, "FrameRateLimit")) + tt("BitrateLimit", xml::text(rc, "BitrateLimit")) +
                    "</tt:RateControl>";
        }
        body += multicast(cfg) + tt("Quality", xml::text(cfg, "Quality")) + "</Configuration></SetVideoEncoderConfiguration>";
        return finish(call(port, path, body));
    }

    SetResult setMedia1(const std::string& token, int w, int h) {
        const auto [port, path] = media1_;
        const Resp g = call(port, path, R"(<GetVideoEncoderConfiguration xmlns="http://www.onvif.org/ver10/media/wsdl"><ConfigurationToken>)" +
                                            xml::escape(token) + "</ConfigurationToken></GetVideoEncoderConfiguration>");
        const std::string cfg = xml::first(g.body, "Configuration");
        if (cfg.empty()) return {false, 502, "could not read the encoder configuration — " + faultOf(g), ""};
        std::string body = std::string(R"(<SetVideoEncoderConfiguration xmlns="http://www.onvif.org/ver10/media/wsdl" xmlns:tt=")") + kTT +
                           "\"><Configuration token=\"" + xml::escape(token) + "\">" + tt("Name", xml::text(cfg, "Name")) +
                           tt("UseCount", xml::text(cfg, "UseCount")) + tt("Encoding", xml::text(cfg, "Encoding")) + "<tt:Resolution>" +
                           tt("Width", std::to_string(w)) + tt("Height", std::to_string(h)) + "</tt:Resolution>" +
                           tt("Quality", xml::text(cfg, "Quality"));
        const std::string rc = xml::first(cfg, "RateControl");
        if (!rc.empty()) {
            body += "<tt:RateControl>" + tt("FrameRateLimit", xml::text(rc, "FrameRateLimit")) +
                    tt("EncodingInterval", xml::text(rc, "EncodingInterval")) + tt("BitrateLimit", xml::text(rc, "BitrateLimit")) +
                    "</tt:RateControl>";
        }
        if (const std::string m4 = xml::first(cfg, "MPEG4"); !m4.empty()) {
            body += "<tt:MPEG4>" + tt("GovLength", xml::text(m4, "GovLength")) + tt("Mpeg4Profile", xml::text(m4, "Mpeg4Profile")) + "</tt:MPEG4>";
        }
        if (const std::string h264 = xml::first(cfg, "H264"); !h264.empty()) {
            body += "<tt:H264>" + tt("GovLength", xml::text(h264, "GovLength")) + tt("H264Profile", xml::text(h264, "H264Profile")) + "</tt:H264>";
        }
        body += multicast(cfg) + tt("SessionTimeout", xml::text(cfg, "SessionTimeout")) +
                "</Configuration><ForcePersistence>true</ForcePersistence></SetVideoEncoderConfiguration>";
        return finish(call(port, path, body));
    }

    Target t_;
    int timeoutMs_;
    long clockOffset_ = 0;
    std::pair<int, std::string> media1_{0, ""}, media2_{0, ""};
    bool usedMedia2_ = false;
    std::map<int, std::unique_ptr<Http>> clients_;
};

}  // namespace

// ---------------------------------------------------------------- public API
Target targetFromRtsp(const std::string& rtspUrl) {
    Target t;
    const size_t scheme = rtspUrl.find("://");
    const std::string rest = scheme == std::string::npos ? rtspUrl : rtspUrl.substr(scheme + 3);
    const size_t slash = rest.find_first_of("/?");
    std::string authority = rest.substr(0, slash);
    const std::string path = slash == std::string::npos ? "" : rest.substr(slash);
    if (const size_t at = authority.rfind('@'); at != std::string::npos) {
        const std::string userinfo = authority.substr(0, at);
        authority = authority.substr(at + 1);
        const size_t colon = userinfo.find(':');
        t.user = percentDecode(userinfo.substr(0, colon));
        if (colon != std::string::npos) t.password = percentDecode(userinfo.substr(colon + 1));
    }
    if (!authority.empty() && authority[0] == '[') t.host = authority.substr(1, authority.find(']') - 1);
    else t.host = authority.substr(0, authority.rfind(':') == std::string::npos ? std::string::npos : authority.rfind(':'));
    // Hikvision: /Streaming/Channels/101 → channel 1 (01 main, 02 sub); /h264/ch2/main/… → channel 2.
    const std::string lp = lower(path);
    if (const size_t c = lp.find("/channels/"); c != std::string::npos) {
        const int d = toInt(lp.substr(c + 10, lp.find_first_not_of("0123456789", c + 10) - c - 10));
        if (d > 0) t.isapiChannel = d >= 100 ? d / 100 : d;
    } else if (const size_t c2 = lp.find("/ch"); c2 != std::string::npos) {
        const int d = toInt(lp.substr(c2 + 3, lp.find_first_not_of("0123456789", c2 + 3) - c2 - 3));
        if (d > 0) t.isapiChannel = d;
    }
    return t;
}

std::vector<Resolution> isapiResolutions(const std::string& capabilitiesXml) {
    auto split = [](const std::string& s) {
        std::vector<int> v;
        size_t start = 0;
        while (start <= s.size()) {
            const size_t comma = s.find(',', start);
            const int n = toInt(s.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
            if (n > 0) v.push_back(n);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        return v;
    };
    const auto ws = split(xml::attr(xml::first(capabilitiesXml, "videoResolutionWidth"), "opt"));
    const auto hs = split(xml::attr(xml::first(capabilitiesXml, "videoResolutionHeight"), "opt"));
    std::vector<Resolution> out;
    for (size_t i = 0; i < std::min(ws.size(), hs.size()); ++i) {
        const Resolution r{ws[i], hs[i]};
        if (std::none_of(out.begin(), out.end(), [&](const Resolution& o) { return o.width == r.width && o.height == r.height; })) out.push_back(r);
    }
    std::sort(out.begin(), out.end(), [](const Resolution& a, const Resolution& b) { return a.width * a.height > b.width * b.height; });
    return out;
}

std::string digestAuthorization(const std::string& challenge, const std::string& method, const std::string& uri,
                                const std::string& user, const std::string& password, int nc, const std::string& cnonce) {
    std::map<std::string, std::string> p;
    for (size_t i = challenge.find(' '); i != std::string::npos && i < challenge.size();) {
        while (i < challenge.size() && (challenge[i] == ' ' || challenge[i] == ',')) ++i;
        const size_t eq = challenge.find('=', i);
        if (eq == std::string::npos) break;
        const std::string key = lower(challenge.substr(i, eq - i));
        std::string value;
        size_t next;
        if (eq + 1 < challenge.size() && challenge[eq + 1] == '"') {
            const size_t end = challenge.find('"', eq + 2);
            value = challenge.substr(eq + 2, end == std::string::npos ? std::string::npos : end - eq - 2);
            next = end == std::string::npos ? std::string::npos : end + 1;
        } else {
            const size_t end = challenge.find(',', eq + 1);
            value = challenge.substr(eq + 1, end == std::string::npos ? std::string::npos : end - eq - 1);
            next = end;
        }
        p[key] = value;
        i = next;
    }
    const std::string realm = p["realm"], nonce = p["nonce"], algorithm = p["algorithm"];
    const bool qopAuth = (", " + lower(p["qop"]) + ",").find("auth,") != std::string::npos ||
                         (", " + lower(p["qop"]) + ",").find(" auth,") != std::string::npos;
    std::string ha1 = crypto::md5Hex(user + ":" + realm + ":" + password);
    if (lower(algorithm) == "md5-sess") ha1 = crypto::md5Hex(ha1 + ":" + nonce + ":" + cnonce);
    const std::string ha2 = crypto::md5Hex(method + ":" + uri);
    char ncs[9];
    std::snprintf(ncs, sizeof ncs, "%08x", nc);
    const std::string response = qopAuth ? crypto::md5Hex(ha1 + ":" + nonce + ":" + ncs + ":" + cnonce + ":auth:" + ha2)
                                         : crypto::md5Hex(ha1 + ":" + nonce + ":" + ha2);
    std::string h = "Digest username=\"" + user + "\", realm=\"" + realm + "\", nonce=\"" + nonce + "\", uri=\"" + uri +
                    "\", response=\"" + response + "\"";
    if (!algorithm.empty()) h += ", algorithm=" + algorithm;
    if (qopAuth) h += std::string(", qop=auth, nc=") + ncs + ", cnonce=\"" + cnonce + "\"";
    if (p.count("opaque")) h += ", opaque=\"" + p["opaque"] + "\"";
    return h;
}

std::string wsseDigest(const std::vector<uint8_t>& nonce, const std::string& created, const std::string& password) {
    std::vector<uint8_t> in = nonce;
    in.insert(in.end(), created.begin(), created.end());
    in.insert(in.end(), password.begin(), password.end());
    return crypto::base64(crypto::sha1(in));
}

CameraInfo readCamera(const std::string& rtspUrl, int timeoutMs) {
    CameraInfo info;
    const Target t = targetFromRtsp(rtspUrl);
    if (t.host.empty()) {
        info.error = "enter the camera's RTSP URL first";
        return info;
    }
    if (knownProtocol(t.host) != "onvif") {
        Isapi isapi(t, timeoutMs);
        const int found = isapi.detect(info);
        if (found == -2) return info;  // nothing answers on port 80
        if (found != 0) {
            if (found == 1) isapi.readStreams(info);
            if (info.ok) rememberProtocol(t.host, "isapi");
            return info;
        }
    }
    info = CameraInfo{};
    Onvif onvif(t, timeoutMs);
    if (!onvif.connect(info)) return info;
    onvif.readStreams(info);
    if (info.ok) rememberProtocol(t.host, "onvif");
    return info;
}

SetResult setResolution(const std::string& rtspUrl, const std::string& stream, int width, int height, int timeoutMs) {
    if (stream != "main" && stream != "sub") return {false, 400, "stream must be main or sub", ""};
    const CameraInfo info = readCamera(rtspUrl, timeoutMs);
    if (!info.ok) return {false, 502, info.error.empty() ? "cannot read the camera's stream settings" : info.error, ""};
    const auto it = std::find_if(info.streams.begin(), info.streams.end(), [&](const StreamInfo& s) { return s.id == stream; });
    if (it == info.streams.end()) return {false, 404, "the camera has no " + stream + " stream", ""};
    if (!it->resolutions.empty() &&
        std::none_of(it->resolutions.begin(), it->resolutions.end(), [&](const Resolution& r) { return r.width == width && r.height == height; })) {
        return {false, 400, "the camera does not offer " + std::to_string(width) + "×" + std::to_string(height) + " on its " + stream + " stream", ""};
    }
    if (it->width == width && it->height == height) return {true, 200, "", "already set"};
    const Target t = targetFromRtsp(rtspUrl);
    SetResult r;
    if (info.protocol == "isapi") {
        r = Isapi(t, timeoutMs).setResolution(stream, width, height);
    } else {
        Onvif onvif(t, timeoutMs);
        CameraInfo tmp;
        if (!onvif.connect(tmp)) return {false, 502, tmp.error, ""};
        r = onvif.setResolution(stream, width, height);
    }
    if (r.ok) {
        LOG_INFO("camctl", t.host << " " << stream << " stream set to " << width << "x" << height << " via " << info.protocol);
    } else {
        LOG_WARN("camctl", t.host << " " << stream << " stream: " << r.error);
    }
    return r;
}

json toJson(const CameraInfo& info) {
    json streams = json::array();
    for (const auto& s : info.streams) {
        json res = json::array();
        for (const auto& r : s.resolutions) res.push_back({r.width, r.height});
        streams.push_back({{"id", s.id}, {"name", s.name}, {"codec", s.codec}, {"width", s.width}, {"height", s.height},
                           {"fps", s.fps}, {"bitrateKbps", s.bitrateKbps}, {"resolutions", res}, {"uri", s.uri}});
    }
    json out = {{"ok", info.ok}, {"protocol", info.protocol}, {"vendor", info.vendor}, {"model", info.model}, {"streams", streams}};
    if (!info.error.empty()) out["error"] = info.error;
    return out;
}

}  // namespace ccplc::camctl
