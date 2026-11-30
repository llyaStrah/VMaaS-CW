#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>

#include "db.hpp"

namespace vmaas::infra::outbox {

using json = nlohmann::json;

std::string queue(Connection& connection, const std::string& event_type,
                  const std::string& aggregate_id, const std::string& correlation_id,
                  const json& payload);

std::string now_rfc3339();

}
