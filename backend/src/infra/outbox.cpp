#include "outbox.hpp"

#include "security.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace vmaas::infra::outbox {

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

std::string queue(Connection& connection, const std::string& event_type,
                  const std::string& aggregate_id, const std::string& correlation_id,
                  const json& payload) {
    const std::string event_id = security::random_uuid();
    const json envelope = {{"eventId", event_id},
                           {"eventType", event_type},
                           {"schemaVersion", 1},
                           {"occurredAt", now_rfc3339()},
                           {"correlationId", correlation_id},
                           {"aggregateId", aggregate_id},
                           {"payload", payload}};
    connection.exec(
        "INSERT INTO outbox_events(id,aggregate_type,aggregate_id,event_type,schema_version,payload) "
        "VALUES($1::uuid,'ORDER',$2,$3,1,$4::jsonb)",
        {event_id, aggregate_id, event_type, envelope.dump()});
    return event_id;
}

} // namespace vmaas::infra::outbox
