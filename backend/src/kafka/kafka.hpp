#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

struct rd_kafka_s;

namespace vmaas::kafka {

using json = nlohmann::json;

namespace topics {
inline constexpr const char* kProvisionRequested = "vm.provision.requested";
inline constexpr const char* kProvisioned = "vm.provisioned";
inline constexpr const char* kProvisionFailed = "vm.provision.failed";
inline constexpr const char* kLifecycleRequested = "vm.lifecycle.requested";
inline constexpr const char* kStateChanged = "vm.state.changed";
inline constexpr const char* kMetricsCollected = "vm.metrics.collected";
inline constexpr const char* kDeadLetter = "vm.events.dlq";
} // namespace topics

struct Message {
    std::string topic;
    std::string key;
    std::string payload;
    long partition{0};
    long long offset{0};
};

struct Envelope {
    std::string event_id;
    std::string event_type;
    int schema_version{1};
    std::string correlation_id;
    std::string aggregate_id;
    json payload;
};

std::optional<Envelope> parse_envelope(const std::string& raw, std::string& error);

class Producer {
public:
    explicit Producer(const std::string& brokers);
    ~Producer();
    Producer(const Producer&) = delete;
    Producer& operator=(const Producer&) = delete;

    bool send(const std::string& topic, const std::string& key, const std::string& payload);
    bool flush(std::chrono::milliseconds timeout);
    const std::string& last_error() const { return last_error_; }

private:
    rd_kafka_s* producer_{nullptr};
    std::string last_error_;
};

class Consumer {
public:
    Consumer(const std::string& brokers, const std::string& group,
             const std::vector<std::string>& topics, int max_attempts);
    ~Consumer();
    Consumer(const Consumer&) = delete;
    Consumer& operator=(const Consumer&) = delete;

    std::optional<Message> poll(int timeout_ms);
    void commit();
    bool reached_retry_limit() const { return attempts_ >= max_attempts_; }

private:
    rd_kafka_s* consumer_{nullptr};
    int max_attempts_{3};
    int attempts_{0};
};

// Routes a message that cannot be processed to vm.events.dlq with the reason and
// the attempt count. The payload keeps the original envelope so an operator can
// replay it manually; secrets are never part of the envelope.
bool publish_to_dlq(Producer& producer, const Message& message, const std::string& reason, int attempts);

} // namespace vmaas::kafka
