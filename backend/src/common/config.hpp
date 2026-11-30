#pragma once

#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace vmaas::config {

inline std::string env(const char* key, const std::string& fallback = {}) {
    const char* value = std::getenv(key);
    return value ? std::string(value) : fallback;
}

inline int env_int(const char* key, int fallback) {
    const std::string value = env(key);
    if (value.empty()) return fallback;
    try {
        return std::stoi(value);
    } catch (...) {
        throw std::runtime_error(std::string("Environment variable ") + key + " must be an integer");
    }
}

inline std::vector<std::string> split_list(const std::string& raw) {
    std::vector<std::string> items;
    std::string current;
    for (const char c : raw) {
        if (c == ',') {
            if (!current.empty()) items.push_back(current);
            current.clear();
        } else if (c != ' ') {
            current += c;
        }
    }
    if (!current.empty()) items.push_back(current);
    return items;
}

// The signing key must come from the environment. A short or missing key is a
// configuration error: the service refuses to start instead of falling back to
// a well-known default that would let anyone forge access tokens.
inline std::string require_jwt_secret() {
    const std::string secret = env("JWT_SECRET");
    if (secret.size() < 32)
        throw std::runtime_error(
            "JWT_SECRET is missing or shorter than 32 characters. "
            "Generate one with: openssl rand -hex 32");
    return secret;
}

inline std::string require_database_url() {
    const std::string url = env("DATABASE_URL");
    if (url.empty())
        throw std::runtime_error("DATABASE_URL is required, e.g. postgresql://vmaas:...@postgres:5432/vmaas");
    return url;
}

struct ApiConfig {
    std::string database_url;
    std::string jwt_secret;
    std::string frontend_dir;
    std::string compute_provider;
    std::vector<std::string> cors_origins;
    std::string access_log;
    int port{8080};
    int threads{4};
    int pool_size{8};
    int access_token_ttl_seconds{900};

    static ApiConfig load() {
        ApiConfig config;
        config.database_url = require_database_url();
        config.jwt_secret = require_jwt_secret();
        config.frontend_dir = env("FRONTEND_DIR", "/usr/local/share/vmaas/frontend");
        config.compute_provider = env("COMPUTE_PROVIDER", "mock");
        config.cors_origins = split_list(env("CORS_ALLOWED_ORIGINS", "http://localhost:3000,http://localhost:5173"));
        config.access_log = env("ACCESS_LOG", "off");
        config.port = env_int("PORT", 8080);
        config.threads = env_int("API_THREADS", 4);
        config.pool_size = env_int("DB_POOL_SIZE", 8);
        config.access_token_ttl_seconds = env_int("ACCESS_TOKEN_TTL_SECONDS", 900);
        return config;
    }
};

struct WorkerConfig {
    std::string database_url;
    std::string kafka_brokers;
    std::string compute_provider;
    std::string consumer_group;
    std::string metrics_source;
    std::string prometheus_url;
    std::string prometheus_cpu_query;
    std::string prometheus_memory_query;
    std::string prometheus_state_query;
    int provisioning_timeout_seconds{180};
    int metrics_interval_seconds{30};
    int max_attempts{3};
    int pending_order_ttl_seconds{900};
    int pending_sweep_interval_seconds{30};

    static WorkerConfig load(const std::string& default_group) {
        WorkerConfig config;
        config.database_url = require_database_url();
        config.kafka_brokers = env("KAFKA_BOOTSTRAP_SERVERS", "kafka:9092");
        config.compute_provider = env("COMPUTE_PROVIDER", "mock");
        config.consumer_group = env("KAFKA_CONSUMER_GROUP", default_group);
        config.metrics_source = env("METRICS_SOURCE", "auto");
        config.prometheus_url = env("PROMETHEUS_URL", "http://prometheus:9090");
        config.prometheus_cpu_query = env("PROMETHEUS_CPU_QUERY",
            "sum(rate(libvirt_domain_info_cpu_time_seconds_total{domain=\"{{vm}}\"}[1m]))");
        config.prometheus_memory_query = env("PROMETHEUS_MEMORY_QUERY",
            "libvirt_domain_info_memory_usage_bytes{domain=\"{{vm}}\"}");
        config.prometheus_state_query = env("PROMETHEUS_STATE_QUERY",
            "libvirt_domain_info_vstate{domain=\"{{vm}}\"}");
        config.provisioning_timeout_seconds = env_int("PROVISIONING_TIMEOUT_SECONDS", 180);
        config.metrics_interval_seconds = env_int("METRICS_INTERVAL_SECONDS", 30);
        config.max_attempts = env_int("PROVISIONING_MAX_ATTEMPTS", 3);
        config.pending_order_ttl_seconds = env_int("PENDING_ORDER_TTL_SECONDS", 900);
        config.pending_sweep_interval_seconds = env_int("PENDING_ORDER_SWEEP_SECONDS", 30);
        return config;
    }
};

} // namespace vmaas::config
