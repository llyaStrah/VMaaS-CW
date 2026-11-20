#include "api_common.hpp"

namespace vmaas::api {
namespace {

json image_json(infra::Result& result, int row) {
    return {{"id", std::stoll(result.str(row, 0))},
            {"providerImageId", result.str(row, 1)},
            {"name", result.str(row, 2)},
            {"osFamily", result.str(row, 3)},
            {"version", result.str(row, 4)}};
}

json flavor_json(infra::Result& result, int row) {
    return {{"id", std::stoll(result.str(row, 0))},
            {"name", result.str(row, 1)},
            {"vcpu", result.i64(row, 2)},
            {"memoryMb", result.i64(row, 3)},
            {"diskGb", result.i64(row, 4)}};
}

} // namespace

void register_catalog_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/api/v1/catalog/images",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!authenticate(runtime, request)) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT id::text,provider_image_id,name,os_family,version FROM images "
                "WHERE active ORDER BY name");
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(image_json(result, i));
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/catalog/flavors",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!authenticate(runtime, request)) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            auto result = db.exec("SELECT id::text,name,vcpu,memory_mb,disk_gb FROM flavors "
                                  "WHERE active ORDER BY vcpu, memory_mb");
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(flavor_json(result, i));
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/projects",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            // Staff see every active project; ordinary users see only their membership.
            auto result = db.exec(
                "SELECT p.id::text,p.name,COALESCE(pm.role_code,'STAFF') "
                "FROM projects p LEFT JOIN project_members pm ON pm.project_id=p.id AND pm.user_id=$1::bigint "
                "WHERE p.status='ACTIVE' AND (pm.user_id IS NOT NULL OR $2::boolean) ORDER BY p.name",
                {actor->id, actor->staff() ? "true" : "false"});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                items.push_back({{"id", std::stoll(result.str(i, 0))},
                                 {"name", result.str(i, 1)},
                                 {"role", result.str(i, 2)}});
            }
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/projects/{1}/quotas",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string project_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            long long id = 0;
            try {
                id = std::stoll(project_id);
            } catch (...) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            auto db = runtime.db();
            std::string code, message;
            if (!ensure_project_visible(runtime, db, id, *actor, code, message)) {
                callback(error_response(404, code, message, correlation));
                return;
            }
            auto result = db.exec(
                "SELECT q.resource,q.limit_value,"
                "COALESCE((SELECT sum(r.amount) FROM resource_reservations r "
                "  WHERE r.project_id=q.project_id AND r.resource=q.resource "
                "  AND r.status IN ('HELD','COMMITTED')),0) "
                "FROM quotas q WHERE q.project_id=$1::bigint ORDER BY q.resource",
                {std::to_string(id)});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                const long long limit = result.i64(i, 1);
                const long long used = result.i64(i, 2);
                items.push_back({{"resource", result.str(i, 0)},
                                 {"limit", limit},
                                 {"used", used},
                                 {"available", limit - used}});
            }
            callback(json_response(200, {{"projectId", id}, {"items", items}}));
        }),
        {Get});
}

} // namespace vmaas::api
