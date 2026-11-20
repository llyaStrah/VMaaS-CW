#include "infra/security.hpp"

#include <iostream>
#include <string>

namespace {
int expect(bool condition, const char* message) {
    if (condition) return 0;
    std::cerr << message << std::endl;
    return 1;
}
} // namespace

int security_tests() {
    using namespace vmaas;
    int failed = 0;
    const std::string secret = "0123456789abcdef0123456789abcdef";

    const std::string token = security::sign_access_token("42", secret, 60);
    const auto claims = security::verify_access_token(token, secret);
    failed += expect(claims.has_value(), "a freshly signed token must verify");
    failed += expect(claims && claims->subject == "42", "the subject must survive signing");
    failed += expect(!security::verify_access_token(token, "another-secret-another-secret-12").has_value(),
                     "a token must not verify with a different key");
    failed += expect(!security::verify_access_token(security::sign_access_token("42", secret, -10), secret).has_value(),
                     "an expired token must be rejected");

    const std::string raw = "vm\x00binary";
    failed += expect(security::base64url_decode(security::base64url_encode(raw)) == raw,
                     "base64url must round-trip binary data");

    failed += expect(security::sha256_hex("abc").size() == 64, "sha256 hex must be 64 characters");
    const std::string first = security::random_uuid();
    const std::string second = security::random_uuid();
    failed += expect(first.size() == 36 && first != second, "UUID generation must produce distinct values");

    if (failed) {
        std::cerr << "security tests failed" << std::endl;
        return 1;
    }
    std::cout << "security tests passed" << std::endl;
    return 0;
}
