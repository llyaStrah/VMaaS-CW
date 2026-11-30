#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>

namespace vmaas::common {

inline std::chrono::milliseconds backoff_delay(std::chrono::milliseconds base, int attempt) {
    constexpr int kMaxShift = 6;
    const int shift = std::clamp(attempt, 0, kMaxShift);
    const long long exponential = base.count() * (1LL << shift);
    thread_local std::mt19937_64 generator{std::random_device{}()};
    std::uniform_int_distribution<long long> jitter(exponential / 2, exponential);
    return std::chrono::milliseconds(jitter(generator));
}

}
