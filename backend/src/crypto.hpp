// Small hash / encoding helpers for camera APIs: MD5 (HTTP digest auth), SHA-1 (ONVIF WS-Security
// password digest) and Base64. Not for anything security-critical beyond those protocols.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ccplc::crypto {

std::string md5Hex(const std::string& data);                 // 32 lowercase hex digits
std::vector<uint8_t> sha1(const std::vector<uint8_t>& data);  // 20 bytes
std::string base64(const std::vector<uint8_t>& data);
std::string base64(const std::string& data);
std::vector<uint8_t> randomBytes(size_t n);

}  // namespace ccplc::crypto
