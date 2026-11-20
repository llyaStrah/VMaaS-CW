#include "../common/config.hpp"
#include "../infra/db.hpp"
#include "../kafka/kafka.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
std::atomic<bool> running{true};

void handle_signal(int) { running = false; }

void log_info(const std::string& message) {
    std::cout << "{\"level\":\"info\",\"service\":\"outbox-relay\",\"message\":\"" << message << "\"}"
              << std::endl;
}

void log_error(const std::string& message, const std::string& error) {
    std::cerr << "{\"level\":\"error\",\"service\":\"outbox-relay\",\"message\":\"" << message
              << "\",\"error\":\"" << error << "\"}" << std::endl;
}

struct OutboxRow {
    std::string id, aggregate_id, event_type, topic, payload;
    int attempts{0};
};

} // namespace

int main() {
    using namespace vmaas;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    std::string database_url;
    std::string brokers;
    try {
        database_url = config::require_database_url();
        brokers = config::env("KAFKA_BOOTSTRAP_SERVERS", "kafka:9092");
    } catch (const std::exception& error) {
        log_error("configuration error", error.what());
        return 1;
    }

    infra::Pool pool(database_url, 2);
    std::unique_ptr<kafka::Producer> producer;
    for (int attempt = 0; attempt < 20 && !producer; ++attempt) {
        try {
            producer = std::make_unique<kafka::Producer>(brokers);
        } catch (const std::exception& error) {
            log_error("waiting for Kafka", error.what());
            std::this_thread::sleep_for(std::chrono::seconds(3));
        }
    }
    if (!producer) {
        log_error("giving up", "Kafka is not reachable");
        return 1;
    }
    log_info("outbox relay started");

    while (running) {
        try {
            auto db = pool.acquire();
            // SKIP LOCKED lets several relay replicas drain the same table safely.
            auto rows = db.exec(
                "SELECT id::text,aggregate_id,event_type,payload::text,attempts FROM outbox_events "
                "WHERE published_at IS NULL ORDER BY created_at LIMIT 50 FOR UPDATE SKIP LOCKED");

            if (rows.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            for (int i = 0; i < rows.row_count(); ++i) {
                OutboxRow row{rows.str(i, 0), rows.str(i, 1), rows.str(i, 2), rows.str(i, 2),
                              rows.str(i, 3), static_cast<int>(rows.i64(i, 4))};
                if (!producer->send(row.topic, row.aggregate_id, row.payload) || !producer->flush(std::chrono::milliseconds(5000))) {
                    db.exec("UPDATE outbox_events SET attempts=attempts+1 WHERE id=$1::uuid", {row.id});
                    log_error("publication failed", producer->last_error());
                    break;
                }
                db.exec("UPDATE outbox_events SET published_at=now(),attempts=attempts+1 WHERE id=$1::uuid",
                        {row.id});
                log_info("published " + row.event_type + " " + row.id);
            }
        } catch (const std::exception& error) {
            log_error("outbox loop", error.what());
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }
    producer->flush(std::chrono::seconds(5));
    log_info("outbox relay stopped");
    return 0;
}
