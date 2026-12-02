#include "api_common.hpp"

#include "../infra/security.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace vmaas::api {
namespace {

json vm_row(infra::Result& result, int row) {
    return {{"id", result.str(row, 0)},
            {"name", result.str(row, 1)},
            {"state", result.str(row, 2)},
            {"orderState", result.str(row, 3)},
            {"privateIp", result.str(row, 4)},
            {"providerVmId", result.str(row, 5)},
            {"createdAt", result.str(row, 6)},
            {"projectId", std::stoll(result.str(row, 7))},
            {"projectName", result.str(row, 8)}};
}

const char* kSelectVm =
    "SELECT vm.order_id::text,vm.name,vm.state,o.state,COALESCE(host(vm.private_ip),''),"
    "COALESCE(vm.provider_vm_id,''),vm.created_at::text,vm.project_id::text,p.name "
    "FROM virtual_machines vm JOIN orders o ON o.id=vm.order_id JOIN projects p ON p.id=vm.project_id ";

bool allowed_action(const std::string& action, const std::string& state) {
    if (action == "start") return state == "STOPPED";
    if (action == "stop") return state == "READY";
    if (action == "reboot") return state == "READY";
    if (action == "delete") return state == "READY" || state == "STOPPED";
    return false;
}

std::string next_state(const std::string& action) {
    if (action == "start") return "STARTING";
    if (action == "stop") return "STOPPING";
    if (action == "delete") return "DELETING";
    return "READY";
}

}

void register_vm_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/api/v1/vms",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            const std::string state = query_param(request, "state");
            long long page = 1, page_size = 20;
            try {
                page = std::max<long long>(1, std::stoll(query_param(request, "page", "1")));
                page_size = std::clamp<long long>(std::stoll(query_param(request, "pageSize", "20")), 1, 100);
            } catch (...) {
                callback(error_response(400, "VALIDATION_ERROR", "page and pageSize must be integers",
                                        correlation));
                return;
            }
            auto db = runtime.db();
            const std::vector<std::optional<std::string>> scope = {
                actor->id, actor->staff() ? "true" : "false", state};
            const std::string where =
                " WHERE vm.state<>'DELETED' AND (EXISTS (SELECT 1 FROM project_members pm "
                "  WHERE pm.project_id=vm.project_id AND pm.user_id=$1::bigint) OR $2::boolean) "
                "  AND ($3='' OR vm.state=$3)";
            auto total = db.exec("SELECT count(*) FROM virtual_machines vm" + where, scope);
            auto page_params = scope;
            page_params.push_back(std::to_string(page_size));
            page_params.push_back(std::to_string((page - 1) * page_size));
            auto result = db.exec(std::string(kSelectVm) + where +
                                      " ORDER BY vm.created_at DESC LIMIT $4::int OFFSET $5::int",
                                  page_params);
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(vm_row(result, i));
            callback(json_response(200, {{"items", items},
                                         {"page", page},
                                         {"pageSize", page_size},
                                         {"total", total.i64(0, 0)}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/vms/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            if (!looks_like_uuid(order_id)) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }
            auto db = runtime.db();
            auto result = db.exec(
                std::string(kSelectVm) +
                    "WHERE vm.order_id=$1::uuid AND (EXISTS (SELECT 1 FROM project_members pm "
                    "  WHERE pm.project_id=vm.project_id AND pm.user_id=$2::bigint) OR $3::boolean)",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            if (result.empty()) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }
            callback(json_response(200, vm_row(result, 0)));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/vms/{1}/actions",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            std::string action = body->value("action", "");
            std::transform(action.begin(), action.end(), action.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (action != "start" && action != "stop" && action != "reboot" && action != "delete") {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "action must be start, stop, reboot or delete", correlation));
                return;
            }
            if (!looks_like_uuid(order_id)) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }

            auto db = runtime.db();
            infra::Transaction transaction(db);
            auto current = db.exec(
                "SELECT o.state,o.project_id::text,o.correlation_id::text FROM orders o "
                "JOIN virtual_machines vm ON vm.order_id=o.id "
                "WHERE o.id=$1::uuid AND (EXISTS (SELECT 1 FROM project_members pm "
                "  WHERE pm.project_id=o.project_id AND pm.user_id=$2::bigint AND pm.role_code<>'VIEWER') "
                "  OR $3::boolean) FOR UPDATE OF o",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            if (current.empty()) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }
            const std::string state = current.str(0, 0);
            const long long project = std::stoll(current.str(0, 1));
            const std::string order_correlation = current.str(0, 2);
            if (!allowed_action(action, state)) {
                callback(error_response(409, "INVALID_VM_STATE",
                                        "Action is not allowed in the current VM state", correlation));
                return;
            }
            const std::string target = next_state(action);
            std::string upper = action;
            std::transform(upper.begin(), upper.end(), upper.begin(),
                           [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            db.exec("UPDATE orders SET state=$2,updated_at=now() WHERE id=$1::uuid", {order_id, target});
            db.exec(
                "INSERT INTO order_events(order_id,from_state,to_state,event_type) "
                "VALUES($1::uuid,$2,$3,$4)",
                {order_id, state, target, upper + "_REQUESTED"});
            queue_event(db, "vm.lifecycle.requested", order_id, order_correlation,
                        {{"orderId", order_id}, {"action", upper}, {"requestedState", target}});
            write_audit(db, *actor, project, "VM_ACTION_REQUESTED", "ORDER", order_id, order_correlation,
                        {{"action", upper}, {"fromState", state}, {"toState", target}});
            transaction.commit();
            callback(json_response(202, {{"orderId", order_id}, {"action", action}, {"state", target}}));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/vms/{1}/metrics",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            if (!looks_like_uuid(order_id)) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }
            const std::string from = query_param(request, "from");
            const std::string to = query_param(request, "to");
            auto db = runtime.db();
            auto visible = db.exec(
                "SELECT 1 FROM virtual_machines vm WHERE vm.order_id=$1::uuid AND "
                "(EXISTS (SELECT 1 FROM project_members pm WHERE pm.project_id=vm.project_id "
                "  AND pm.user_id=$2::bigint) OR $3::boolean)",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            if (visible.empty()) {
                callback(error_response(404, "NOT_FOUND", "VM not found", correlation));
                return;
            }
            auto result = db.exec(
                "SELECT m.metric_name,m.value,m.unit,m.observed_at::text,m.source FROM metric_samples m "
                "JOIN virtual_machines vm ON vm.id=m.vm_id WHERE vm.order_id=$1::uuid "
                "AND m.observed_at >= COALESCE($2::timestamptz, now()-interval '1 hour') "
                "AND m.observed_at <= COALESCE($3::timestamptz, now()) "
                "ORDER BY m.observed_at ASC LIMIT 2000",
                {order_id,
                 from.empty() ? std::nullopt : std::optional<std::string>(from),
                 to.empty() ? std::nullopt : std::optional<std::string>(to)});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                items.push_back({{"metricName", result.str(i, 0)},
                                 {"value", result.number(i, 1)},
                                 {"unit", result.str(i, 2)},
                                 {"observedAt", result.str(i, 3)},
                                 {"source", result.str(i, 4)}});
            }
            callback(json_response(200, {{"items", items},
                                         {"from", from.empty() ? "now()-1h" : from},
                                         {"to", to.empty() ? "now()" : to}}));
        }),
        {Get});
}

}
