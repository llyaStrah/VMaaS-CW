#include "security.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <nlohmann/json.hpp>

namespace vmaas::security {
namespace {
using json = nlohmann::json;

std::string hmac_sha256(const std::string& data, const std::string& secret) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()),
         reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest, &length);
    return std::string(reinterpret_cast<char*>(digest), length);
}
} // namespace

std::string base64url_encode(const std::string& raw) {
    std::string out(((raw.size() + 2) / 3) * 4, '\0');
    const int written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                        reinterpret_cast<const unsigned char*>(raw.data()),
                                        static_cast<int>(raw.size()));
    out.resize(static_cast<std::size_t>(std::max(written, 0)));
    for (char& c : out) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!out.empty() && out.back() == '=') out.pop_back();
    return out;
}

std::string base64url_decode(std::string in) {
    for (char& c : in) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }
    while (in.size() % 4 != 0) in.push_back('=');
    std::string out(in.size(), '\0');
    const int written = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                        reinterpret_cast<const unsigned char*>(in.data()),
                                        static_cast<int>(in.size()));
    if (written < 0) return {};
    int padding = 0;
    if (!in.empty() && in.back() == '=') ++padding;
    if (in.size() > 1 && in[in.size() - 2] == '=') ++padding;
    out.resize(static_cast<std::size_t>(std::max(written - padding, 0)));
    return out;
}

std::string sign_access_token(const std::string& subject, const std::string& secret, long long ttl_seconds) {
    json payload = {{"sub", subject},
                    {"iat", static_cast<long long>(std::time(nullptr))},
                    {"exp", static_cast<long long>(std::time(nullptr)) + ttl_seconds}};
    const std::string signing =
        base64url_encode(R"({"alg":"HS256","typ":"JWT"})") + "." + base64url_encode(payload.dump());
    return signing + "." + base64url_encode(hmac_sha256(signing, secret));
}

std::optional<TokenClaims> verify_access_token(const std::string& token, const std::string& secret) {
    const auto first = token.find('.');
    if (first == std::string::npos) return std::nullopt;
    const auto second = token.find('.', first + 1);
    if (second == std::string::npos) return std::nullopt;

    const std::string signing = token.substr(0, second);
    const std::string actual = base64url_decode(token.substr(second + 1));
    const std::string expected = hmac_sha256(signing, secret);
    if (actual.size() != expected.size() || !constant_time_equals(actual, expected)) return std::nullopt;

    json payload;
    try {
        payload = json::parse(base64url_decode(token.substr(first + 1, second - first - 1)));
    } catch (...) {
        return std::nullopt;
    }
    if (!payload.contains("sub") || !payload.contains("exp")) return std::nullopt;
    TokenClaims claims;
    claims.subject = payload["sub"].is_string() ? payload["sub"].get<std::string>()
                                                : std::to_string(payload["sub"].get<long long>());
    claims.expires_at = payload["exp"].get<long long>();
    if (claims.expires_at < static_cast<long long>(std::time(nullptr))) return std::nullopt;
    return claims;
}

std::string sha256_hex(const std::string& value) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    EVP_Digest(value.data(), value.size(), digest, &length, EVP_sha256(), nullptr);
    std::string hex;
    hex.reserve(length * 2);
    char buffer[3];
    for (unsigned int i = 0; i < length; ++i) {
        std::snprintf(buffer, sizeof(buffer), "%02x", digest[i]);
        hex += buffer;
    }
    return hex;
}

std::string random_uuid() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) return {};
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
    char buffer[37];
    std::snprintf(buffer, sizeof(buffer),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
                  bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buffer);
}

bool constant_time_equals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

} // namespace vmaas::security
