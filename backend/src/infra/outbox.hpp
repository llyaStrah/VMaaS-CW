#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>

#include "db.hpp"

namespace vmaas::infra::outbox {

using json = nlohmann::json;

// Inserts a versioned event envelope into outbox_events inside the caller's
// transaction. Returning the event id lets callers put it in logs and in the
// audit trail without a second round trip.
std::string queue(Connection& connection, const std::string& event_type,
                  const std::string& aggregate_id, const std::string& correlation_id,
                  const json& payload);

std::string now_rfc3339();

} // namespace vmaas::infra::outbox
