#pragma once

#include <optional>
#include <string>
#include <vector>

namespace vmaas::security {

std::string base64url_encode(const std::string& raw);
std::string base64url_decode(std::string in);

// HMAC-SHA256 based access token (HS256 JWT).
std::string sign_access_token(const std::string& subject, const std::string& secret, long long ttl_seconds);

struct TokenClaims {
    std::string subject;
    long long expires_at{0};
};

std::optional<TokenClaims> verify_access_token(const std::string& token, const std::string& secret);

std::string sha256_hex(const std::string& value);
std::string random_uuid();
bool constant_time_equals(const std::string& a, const std::string& b);

} // namespace vmaas::security
