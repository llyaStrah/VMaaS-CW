#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>

namespace vmaas::common {

// Exponential backoff with "equal jitter": the deterministic part of the delay
// grows as base * 2^attempt, and a random half is added on top. Without the
// random part every client that failed at the same moment retries at the same
// moment again, which keeps an overloaded dependency overloaded. The shift is
// capped so that a large attempt counter cannot overflow the delay.
inline std::chrono::milliseconds backoff_delay(std::chrono::milliseconds base, int attempt) {
    constexpr int kMaxShift = 6;
    const int shift = std::clamp(attempt, 0, kMaxShift);
    const long long exponential = base.count() * (1LL << shift);
    thread_local std::mt19937_64 generator{std::random_device{}()};
    std::uniform_int_distribution<long long> jitter(exponential / 2, exponential);
    return std::chrono::milliseconds(jitter(generator));
}

} // namespace vmaas::common
