#include "kafka.hpp"

#include <librdkafka/rdkafka.h>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>

#include "../infra/outbox.hpp"

namespace vmaas::kafka {
namespace {
rd_kafka_t* as_producer(rd_kafka_s* handle) { return reinterpret_cast<rd_kafka_t*>(handle); }
rd_kafka_t* as_consumer(rd_kafka_s* handle) { return reinterpret_cast<rd_kafka_t*>(handle); }

void log_error(const std::string& service, const std::string& message, const std::string& error) {
    std::cerr << "{\"level\":\"error\",\"service\":\"" << service << "\",\"message\":\"" << message
              << "\",\"error\":\"" << error << "\"}" << std::endl;
}
} // namespace

std::optional<Envelope> parse_envelope(const std::string& raw, std::string& error) {
    try {
        const auto body = json::parse(raw);
        Envelope envelope;
        envelope.event_id = body.at("eventId").get<std::string>();
        envelope.event_type = body.at("eventType").get<std::string>();
        envelope.schema_version = body.value("schemaVersion", 1);
        envelope.correlation_id = body.value("correlationId", "");
        envelope.aggregate_id = body.value("aggregateId", "");
        envelope.payload = body.value("payload", json::object());
        if (envelope.event_id.empty() || envelope.event_type.empty()) {
            error = "eventId and eventType are required";
            return std::nullopt;
        }
        return envelope;
    } catch (const json::exception& exception) {
        error = std::string("invalid event envelope: ") + exception.what();
        return std::nullopt;
    }
}

Producer::Producer(const std::string& brokers) {
    char error[512] = {0};
    rd_kafka_conf_t* config = rd_kafka_conf_new();
    const auto set = [&](const char* key, const char* value) {
        if (rd_kafka_conf_set(config, key, value, error, sizeof(error)) != RD_KAFKA_CONF_OK)
            throw std::runtime_error(std::string("Kafka producer config ") + key + ": " + error);
    };
    set("bootstrap.servers", brokers.c_str());
    set("acks", "all");
    set("enable.idempotence", "true");
    set("message.timeout.ms", "10000");
    producer_ = reinterpret_cast<rd_kafka_s*>(rd_kafka_new(RD_KAFKA_PRODUCER, config, error, sizeof(error)));
    if (!producer_) throw std::runtime_error(std::string("Kafka producer init failed: ") + error);
}

Producer::~Producer() {
    if (!producer_) return;
    rd_kafka_flush(as_producer(producer_), 5000);
    rd_kafka_destroy(as_producer(producer_));
}

bool Producer::send(const std::string& topic, const std::string& key, const std::string& payload) {
    if (!producer_) return false;
    const auto result = rd_kafka_producev(
        as_producer(producer_), RD_KAFKA_V_TOPIC(topic.c_str()),
        RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY),
        RD_KAFKA_V_VALUE(const_cast<char*>(payload.data()), payload.size()),
        RD_KAFKA_V_KEY(const_cast<char*>(key.data()), key.size()), RD_KAFKA_V_END);
    if (result != RD_KAFKA_RESP_ERR_NO_ERROR) {
        last_error_ = rd_kafka_err2str(result);
        log_error("kafka", "could not enqueue message", last_error_);
        return false;
    }
    rd_kafka_poll(as_producer(producer_), 0);
    return true;
}

bool Producer::flush(std::chrono::milliseconds timeout) {
    if (!producer_) return false;
    const auto result = rd_kafka_flush(as_producer(producer_), static_cast<int>(timeout.count()));
    if (result != RD_KAFKA_RESP_ERR_NO_ERROR) {
        last_error_ = rd_kafka_err2str(result);
        return false;
    }
    return true;
}

Consumer::Consumer(const std::string& brokers, const std::string& group,
                   const std::vector<std::string>& topics, int max_attempts)
    : max_attempts_(max_attempts < 1 ? 1 : max_attempts) {
    char error[512] = {0};
    rd_kafka_conf_t* config = rd_kafka_conf_new();
    const auto set = [&](const char* key, const char* value) {
        if (rd_kafka_conf_set(config, key, value, error, sizeof(error)) != RD_KAFKA_CONF_OK)
            throw std::runtime_error(std::string("Kafka consumer config ") + key + ": " + error);
    };
    set("bootstrap.servers", brokers.c_str());
    set("group.id", group.c_str());
    set("auto.offset.reset", "earliest");
    set("enable.auto.commit", "false");
    set("max.poll.interval.ms", "300000");
    consumer_ = reinterpret_cast<rd_kafka_s*>(rd_kafka_new(RD_KAFKA_CONSUMER, config, error, sizeof(error)));
    if (!consumer_) throw std::runtime_error(std::string("Kafka consumer init failed: ") + error);
    rd_kafka_poll_set_consumer(as_consumer(consumer_));

    rd_kafka_topic_partition_list_t* list = rd_kafka_topic_partition_list_new(
        static_cast<int>(topics.size()));
    for (const auto& topic : topics)
        rd_kafka_topic_partition_list_add(list, topic.c_str(), RD_KAFKA_PARTITION_UA);
    const auto result = rd_kafka_subscribe(as_consumer(consumer_), list);
    rd_kafka_topic_partition_list_destroy(list);
    if (result != RD_KAFKA_RESP_ERR_NO_ERROR)
        throw std::runtime_error(std::string("Kafka subscribe failed: ") + rd_kafka_err2str(result));
}

Consumer::~Consumer() {
    if (!consumer_) return;
    rd_kafka_consumer_close(as_consumer(consumer_));
    rd_kafka_destroy(as_consumer(consumer_));
}

std::optional<Message> Consumer::poll(int timeout_ms) {
    if (!consumer_) return std::nullopt;
    rd_kafka_message_t* raw = rd_kafka_consumer_poll(as_consumer(consumer_), timeout_ms);
    if (!raw) return std::nullopt;
    if (raw->err) {
        if (raw->err != RD_KAFKA_RESP_ERR__PARTITION_EOF)
            log_error("kafka", "consumer error", rd_kafka_message_errstr(raw));
        rd_kafka_message_destroy(raw);
        return std::nullopt;
    }
    Message message;
    message.topic = raw->rkt ? rd_kafka_topic_name(raw->rkt) : "";
    message.partition = raw->partition;
    message.offset = raw->offset;
    message.key = raw->key ? std::string(static_cast<const char*>(raw->key), raw->key_len) : "";
    message.payload = raw->payload ? std::string(static_cast<const char*>(raw->payload), raw->len) : "";
    rd_kafka_message_destroy(raw);
    return message;
}

void Consumer::commit() {
    if (!consumer_) return;
    // Synchronous commit after the business result is durable, so redelivery
    // happens only when processing did not finish.
    const auto result = rd_kafka_commit(as_consumer(consumer_), nullptr, 1);
    if (result != RD_KAFKA_RESP_ERR_NO_ERROR)
        log_error("kafka", "offset commit failed", rd_kafka_err2str(result));
}

bool publish_to_dlq(Producer& producer, const Message& message, const std::string& reason, int attempts) {
    json envelope;
    try {
        envelope = json::parse(message.payload);
    } catch (...) {
        envelope = {{"raw", message.payload.substr(0, 4000)}};
    }
    json body = {{"eventId", envelope.value("eventId", "")},
                 {"eventType", envelope.value("eventType", "")},
                 {"schemaVersion", 1},
                 {"occurredAt", infra::outbox::now_rfc3339()},
                 {"correlationId", envelope.value("correlationId", "")},
                 {"aggregateId", envelope.value("aggregateId", "")},
                 {"payload",
                  {{"sourceTopic", message.topic},
                   {"reason", reason.substr(0, 2000)},
                   {"attempts", attempts},
                   {"original", envelope}}}};
    return producer.send(topics::kDeadLetter, message.key, body.dump());
}

} // namespace vmaas::kafka
