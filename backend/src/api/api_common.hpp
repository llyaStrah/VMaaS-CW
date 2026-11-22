#pragma once

#include <drogon/drogon.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <optional>
#include <string>
#include <vector>

#include "../common/config.hpp"
#include "../infra/db.hpp"

namespace vmaas::api {

using json = nlohmann::json;
using Handler = std::function<void(const drogon::HttpRequestPtr&,
                                   std::function<void(const drogon::HttpResponsePtr&)>&&)>;
using PathHandler = std::function<void(const drogon::HttpRequestPtr&,
                                       std::function<void(const drogon::HttpResponsePtr&)>&&,
                                       std::string)>;
using PathHandler2 = std::function<void(const drogon::HttpRequestPtr&,
                                        std::function<void(const drogon::HttpResponsePtr&)>&&,
                                        std::string, std::string)>;

struct Runtime {
    config::ApiConfig config;
    infra::Pool* pool{nullptr};
    std::atomic<long long> http_requests{0};
    std::atomic<long long> http_errors{0};
    std::atomic<long long> orders_accepted{0};
    std::atomic<long long> auth_failures{0};
    std::string openapi_yaml;

    infra::Connection db() { return pool->acquire(); }
};

struct Actor {
    std::string id;
    std::string email;
    std::string display_name;
    std::vector<std::string> roles;
    bool admin{false};
    bool is_operator{false};

    // Staff roles may read every project (an operator supervises the whole
    // installation); ordinary users are always limited to their membership.
    bool staff() const { return admin || is_operator; }
};

struct ProjectAccess {
    bool member{false};
    bool writer{false};
    std::string role; // OWNER / MEMBER / VIEWER, empty when not a member
};

// --- HTTP helpers ---------------------------------------------------------

drogon::HttpResponsePtr json_response(int status, const json& body);
drogon::HttpResponsePtr error_response(int status, const std::string& code, const std::string& message,
                                       const std::string& correlation_id, const json& details = nullptr);
drogon::HttpResponsePtr no_content();
bool looks_like_uuid(const std::string& value);
std::string correlation_id(const drogon::HttpRequestPtr& request);
std::string query_param(const drogon::HttpRequestPtr& request, const std::string& name,
                        const std::string& fallback = {});
std::optional<std::string> bearer_token(const drogon::HttpRequestPtr& request);
std::optional<json> parse_body(const drogon::HttpRequestPtr& request, std::string& error);
bool has_role(const Actor& actor, const std::string& role);

// --- Authentication and authorization ------------------------------------

std::optional<Actor> authenticate(Runtime& runtime, const drogon::HttpRequestPtr& request);
ProjectAccess project_access(infra::Connection& db, long long project_id, const Actor& actor);
bool ensure_project_visible(Runtime& runtime, infra::Connection& db, long long project_id,
                            const Actor& actor, std::string& code, std::string& message);
void write_audit(infra::Connection& db, const Actor& actor, const std::optional<long long>& project_id,
                 const std::string& action, const std::string& object_type,
                 const std::string& object_id, const std::string& correlation,
                 const json& details = json::object());

// --- Messaging ------------------------------------------------------------

// Writes a message in the transactional outbox, in the same transaction as the
// state change. The relay publishes it later, so a crash between DB commit and
// Kafka publication cannot lose the event or duplicate the business effect.
std::string queue_event(infra::Connection& db, const std::string& event_type,
                        const std::string& aggregate_id, const std::string& correlation_id,
                        const json& payload);

// --- Route registration --------------------------------------------------

void register_auth_routes(Runtime& runtime);
void register_catalog_routes(Runtime& runtime);
void register_order_routes(Runtime& runtime);
void register_vm_routes(Runtime& runtime);
void register_admin_routes(Runtime& runtime);
void register_system_routes(Runtime& runtime);

// Wraps a handler so unexpected exceptions become a documented JSON error
// instead of a dropped connection or an internal stack trace. `guarded_path`
// is the variant for routes with a `{1}` path parameter.
Handler guarded(Runtime& runtime, Handler handler);
PathHandler guarded_path(Runtime& runtime, PathHandler handler);
PathHandler2 guarded_path2(Runtime& runtime, PathHandler2 handler);

} // namespace vmaas::api
