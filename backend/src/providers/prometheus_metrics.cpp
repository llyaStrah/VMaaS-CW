#include "prometheus_metrics.hpp"

#include "../common/backoff.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace vmaas::providers {
namespace {
using json = nlohmann::json;

std::size_t write_callback(char* data, std::size_t size, std::size_t count, void* user) {
    auto* buffer = static_cast<std::string*>(user);
    buffer->append(data, size * count);
    return size * count;
}

std::string replace_all(std::string value, const std::string& needle, const std::string& replacement) {
    std::size_t position = 0;
    while ((position = value.find(needle, position)) != std::string::npos) {
        value.replace(position, needle.size(), replacement);
        position += replacement.size();
    }
    return value;
}

std::string url_encode(const std::string& value) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

std::string trim_url(std::string url) {
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

std::string now_rfc3339() {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &seconds);
#else
    gmtime_r(&seconds, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

} // namespace

PrometheusMetricsProvider::PrometheusMetricsProvider(PrometheusSettings settings)
    : settings_(std::move(settings)) {
    static bool curl_initialized = false;
    if (!curl_initialized) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        curl_initialized = true;
    }
}

double PrometheusMetricsProvider::query_scalar(const std::string& promql) const {
    const std::string url = trim_url(settings_.base_url) + "/api/v1/query?query=" + url_encode(promql);
    std::string last_error;
    for (int attempt = 0; attempt <= settings_.retries; ++attempt) {
        std::string buffer;
        CURL* curl = curl_easy_init();
        if (!curl) throw std::runtime_error("could not initialize the Prometheus HTTP client");
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(settings_.timeout_seconds));
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, static_cast<long>(settings_.timeout_seconds));
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        if (!settings_.base_url.starts_with("https://")) {
            // Local stand: Prometheus is reachable over plain HTTP on the compose network.
            curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
        }
        const CURLcode status = curl_easy_perform(curl);
        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        curl_easy_cleanup(curl);

        if (status == CURLE_OK && http_status == 200) {
            try {
                const auto body = json::parse(buffer);
                const auto& result = body.at("data").at("result");
                if (!result.is_array() || result.empty()) return std::nan("");
                const auto& value = result.at(0).at("value").at(1);
                return value.is_string() ? std::stod(value.get<std::string>()) : value.get<double>();
            } catch (const std::exception& error) {
                last_error = std::string("unexpected Prometheus response: ") + error.what();
            }
        } else {
            last_error = status != CURLE_OK ? curl_easy_strerror(status)
                                            : "HTTP status " + std::to_string(http_status);
        }
        if (attempt < settings_.retries)
            std::this_thread::sleep_for(common::backoff_delay(std::chrono::milliseconds(200), attempt));
    }
    throw std::runtime_error("Prometheus query failed: " + last_error);
}

std::vector<ports::MetricSample> PrometheusMetricsProvider::collect(const std::string& /*provider_vm_id*/,
                                                                   const std::string& monitoring_name) {
    // Prometheus labels the VM by the libvirt domain name; the worker passes it
    // (and never an empty value) so the query templates stay independent of the
    // provider's own naming.
    const std::string observed = now_rfc3339();
    std::vector<ports::MetricSample> samples;

    const std::pair<const char*, std::string> queries[] = {
        {"vm_cpu_usage_ratio", settings_.cpu_query},
        {"vm_memory_bytes", settings_.memory_query},
        {"vm_state", settings_.state_query}};
    const char* units[] = {"ratio", "bytes", "state"};

    for (std::size_t i = 0; i < std::size(queries); ++i) {
        if (queries[i].second.empty()) continue;
        try {
            const double value = query_scalar(replace_all(queries[i].second, "{{vm}}", monitoring_name));
            if (std::isnan(value)) continue;
            samples.push_back({queries[i].first, value, units[i], observed, "prometheus"});
        } catch (const std::exception& error) {
            std::cerr << "{\"level\":\"warn\",\"service\":\"metrics\",\"message\":\"prometheus query failed\","
                      << "\"metric\":\"" << queries[i].first << "\",\"error\":\"" << error.what() << "\"}"
                      << std::endl;
        }
    }
    return samples;
}

bool PrometheusMetricsProvider::healthy() {
    try {
        // vector(1) keeps the response in the vector shape query_scalar parses.
        query_scalar("vector(1)");
        return true;
    } catch (...) {
        return false;
    }
}

SyntheticMetricsProvider::SyntheticMetricsProvider(std::string reason) : reason_(std::move(reason)) {}

std::vector<ports::MetricSample> SyntheticMetricsProvider::collect(const std::string& provider_vm_id,
                                                                  const std::string& monitoring_name) {
    std::hash<std::string> hasher;
    const std::size_t seed = hasher(provider_vm_id.empty() ? monitoring_name : provider_vm_id);
    const double phase = static_cast<double>(seed % 1000) / 1000.0;
    const double wobble = std::sin(std::time(nullptr) / 30.0 + phase * 6.28318);
    const std::string observed = now_rfc3339();
    return {
        {"vm_cpu_usage_ratio", 0.15 + 0.35 * (wobble + 1.0) / 2.0, "ratio", observed, "synthetic"},
        {"vm_memory_bytes", 1024.0 * 1024.0 * 1024.0 * (1.0 + 0.25 * (wobble + 1.0) / 2.0), "bytes",
         observed, "synthetic"},
        {"vm_state", 1.0, "state", observed, "synthetic"},
    };
}

std::unique_ptr<ports::MetricsProvider> make_metrics_provider(const std::string& source,
                                                             const PrometheusSettings& settings) {
    if (source == "synthetic") return std::make_unique<SyntheticMetricsProvider>("configured");
    // "auto" prefers the real API and reports clearly when it is unavailable; the
    // metrics worker decides per cycle whether to fall back.
    return std::make_unique<PrometheusMetricsProvider>(settings);
}

} // namespace vmaas::providers
