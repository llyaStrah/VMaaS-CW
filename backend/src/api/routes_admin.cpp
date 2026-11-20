#include "api_common.hpp"

#include <algorithm>
#include <cctype>
#include <regex>

namespace vmaas::api {

namespace {

// Validated before the value reaches the database: an unparsable filter used to
// surface as a 500 from the PostgreSQL cast instead of a documented 400.
bool looks_like_uuid(const std::string& value) {
    if (value.size() != 36) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool looks_like_timestamp(const std::string& value) {
    static const std::regex pattern(
        R"(^\d{4}-\d{2}-\d{2}([T ]\d{2}:\d{2}(:\d{2}(\.\d+)?)?(Z|[+-]\d{2}:?\d{2})?)?$)");
    return std::regex_match(value, pattern);
}

} // namespace

void register_admin_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/api/v1/admin/audit",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            if (!actor->staff()) {
                callback(error_response(403, "FORBIDDEN", "Audit log requires the ADMIN or OPERATOR role",
                                        correlation));
                return;
            }
            long long page = 1, page_size = 50;
            try {
                page = std::max<long long>(1, std::stoll(query_param(request, "page", "1")));
                page_size = std::clamp<long long>(std::stoll(query_param(request, "pageSize", "50")), 1, 200);
            } catch (...) {
                callback(error_response(400, "VALIDATION_ERROR", "page and pageSize must be integers",
                                        correlation));
                return;
            }
            const std::string action = query_param(request, "action");
            const std::string object_type = query_param(request, "objectType");
            const std::string correlation_filter = query_param(request, "correlationId");
            const std::string from = query_param(request, "from");
            const std::string to = query_param(request, "to");

            if (!correlation_filter.empty() && !looks_like_uuid(correlation_filter)) {
                callback(error_response(400, "VALIDATION_ERROR", "correlationId must be a UUID",
                                        correlation));
                return;
            }
            if ((!from.empty() && !looks_like_timestamp(from)) ||
                (!to.empty() && !looks_like_timestamp(to))) {
                callback(error_response(400, "VALIDATION_ERROR", "from and to must be ISO-8601 timestamps",
                                        correlation));
                return;
            }

            const std::vector<std::optional<std::string>> params = {
                action.empty() ? std::optional<std::string>() : std::optional<std::string>(action),
                object_type.empty() ? std::optional<std::string>() : std::optional<std::string>(object_type),
                correlation_filter.empty() ? std::optional<std::string>()
                                           : std::optional<std::string>(correlation_filter),
                from.empty() ? std::optional<std::string>() : std::optional<std::string>(from),
                to.empty() ? std::optional<std::string>() : std::optional<std::string>(to)};
            const std::string where =
                " WHERE ($1::text IS NULL OR a.action=$1) "
                "  AND ($2::text IS NULL OR a.object_type=$2) "
                "  AND ($3::uuid IS NULL OR a.correlation_id=$3::uuid) "
                "  AND ($4::timestamptz IS NULL OR a.occurred_at >= $4::timestamptz) "
                "  AND ($5::timestamptz IS NULL OR a.occurred_at <= $5::timestamptz)";

            auto db = runtime.db();
            auto total = db.exec("SELECT count(*) FROM audit_log a" + where, params);
            auto page_params = params;
            page_params.push_back(std::to_string(page_size));
            page_params.push_back(std::to_string((page - 1) * page_size));
            auto result = db.exec(
                "SELECT a.id,a.action,a.object_type,a.object_id,a.correlation_id::text,a.occurred_at::text,"
                "a.details::text,COALESCE(u.email,'system'),COALESCE(p.name,'') "
                "FROM audit_log a LEFT JOIN users u ON u.id=a.actor_user_id "
                "LEFT JOIN projects p ON p.id=a.project_id" + where +
                    " ORDER BY a.occurred_at DESC, a.id DESC LIMIT $6::int OFFSET $7::int",
                page_params);

            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                json details = json::object();
                const auto raw = result.at(i, 6);
                if (raw) {
                    try {
                        details = json::parse(*raw);
                    } catch (...) {
                    }
                }
                items.push_back({{"id", result.i64(i, 0)},
                                 {"action", result.str(i, 1)},
                                 {"objectType", result.str(i, 2)},
                                 {"objectId", result.str(i, 3)},
                                 {"correlationId", result.str(i, 4)},
                                 {"occurredAt", result.str(i, 5)},
                                 {"details", details},
                                 {"actor", result.str(i, 7)},
                                 {"projectName", result.str(i, 8)}});
            }
            callback(json_response(200, {{"items", items},
                                         {"page", page},
                                         {"pageSize", page_size},
                                         {"total", total.i64(0, 0)}}));
        }),
        {Get});
}

} // namespace vmaas::api
