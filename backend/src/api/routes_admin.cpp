#include "api_common.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>

namespace vmaas::api {

namespace {

using Callback = std::function<void(const drogon::HttpResponsePtr&)>;

bool looks_like_timestamp(const std::string& value) {
    static const std::regex pattern(
        R"(^\d{4}-\d{2}-\d{2}([T ]\d{2}:\d{2}(:\d{2}(\.\d+)?)?(Z|[+-]\d{2}:?\d{2})?)?$)");
    return std::regex_match(value, pattern);
}

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

// Strings from a request body: `present` separates an absent field from a
// malformed one, and the value is trimmed and length-checked.
struct StringField {
    bool present{false};
    bool valid{true};
    std::string value;
};

StringField string_field(const json& body, const char* key, std::size_t max_length) {
    StringField field;
    if (!body.contains(key) || body[key].is_null()) return field;
    field.present = true;
    if (!body[key].is_string()) {
        field.valid = false;
        return field;
    }
    field.value = trim(body[key].get<std::string>());
    if (field.value.empty() || field.value.size() > max_length) field.valid = false;
    return field;
}

// A concurrent create can slip between the duplicate check and the insert; the
// unique index still reports it as a 409 instead of a 500.
bool is_duplicate_key(const infra::DbError& error) {
    return std::string(error.what()).find("duplicate key") != std::string::npos;
}

std::optional<long long> parse_id(const std::string& raw) {
    try {
        std::size_t consumed = 0;
        const long long value = std::stoll(raw, &consumed);
        if (consumed != raw.size() || value <= 0) return std::nullopt;
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

bool valid_project_status(const std::string& status) {
    return status == "ACTIVE" || status == "SUSPENDED" || status == "ARCHIVED";
}

bool valid_member_role(const std::string& role) {
    return role == "OWNER" || role == "MEMBER" || role == "VIEWER";
}

// Global roles live in roles/user_roles and are assigned outside projects.
bool valid_global_role(const std::string& role) {
    return role == "USER" || role == "ADMIN" || role == "OPERATOR";
}

bool has_code(const std::vector<std::string>& roles, const std::string& code) {
    return std::find(roles.begin(), roles.end(), code) != roles.end();
}

bool valid_resource(const std::string& resource) {
    return resource == "VCPU" || resource == "MEMORY_MB" || resource == "DISK_GB" || resource == "INSTANCE";
}

// Quota limits arrive as {"VCPU": 16, ...}: only the four known resources are
// accepted and every limit must be a non-negative integer.
bool read_quota_limits(const json& body, std::map<std::string, long long>& limits,
                       std::string& message) {
    for (const auto& [resource, value] : body.items()) {
        if (!valid_resource(resource)) {
            message = "Unsupported quota resource: " + resource;
            return false;
        }
        if (!value.is_number_integer() && !value.is_number_unsigned()) {
            message = "Quota limit for " + resource + " must be an integer";
            return false;
        }
        const long long limit = value.get<long long>();
        if (limit < 0 || limit > 1000000000LL) {
            message = "Quota limit for " + resource + " is out of range";
            return false;
        }
        limits[resource] = limit;
    }
    return true;
}

std::optional<Actor> require_staff(Runtime& runtime, const drogon::HttpRequestPtr& request,
                                   const Callback& callback, const std::string& correlation) {
    const auto actor = authenticate(runtime, request);
    if (!actor) {
        callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
        return std::nullopt;
    }
    if (!actor->staff()) {
        callback(error_response(403, "FORBIDDEN", "This operation requires the ADMIN or OPERATOR role",
                                correlation));
        return std::nullopt;
    }
    return actor;
}

std::optional<Actor> require_admin(Runtime& runtime, const drogon::HttpRequestPtr& request,
                                   const Callback& callback, const std::string& correlation) {
    const auto actor = authenticate(runtime, request);
    if (!actor) {
        callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
        return std::nullopt;
    }
    if (!actor->admin) {
        callback(error_response(403, "FORBIDDEN", "This operation requires the ADMIN role", correlation));
        return std::nullopt;
    }
    return actor;
}

bool project_exists(infra::Connection& db, long long project_id) {
    auto result = db.exec("SELECT 1 FROM projects WHERE id=$1::bigint", {std::to_string(project_id)});
    return !result.empty();
}

// The admin endpoints compare project names case-insensitively, so the check is
// explicit instead of relying on the SQL error text.
bool project_name_taken(infra::Connection& db, const std::string& name, long long exclude_id = 0) {
    auto result = db.exec("SELECT 1 FROM projects WHERE lower(name)=lower($1) AND id<>$2::bigint",
                          {name, std::to_string(exclude_id)});
    return !result.empty();
}

json project_row(infra::Result& result, int row) {
    return {{"id", std::stoll(result.str(row, 0))},
            {"name", result.str(row, 1)},
            {"status", result.str(row, 2)},
            {"createdAt", result.str(row, 3)},
            {"members", result.i64(row, 4)},
            {"orders", result.i64(row, 5)},
            {"ownerEmail", result.str(row, 6)}};
}

json image_row(infra::Result& result, int row) {
    return {{"id", std::stoll(result.str(row, 0))},
            {"providerImageId", result.str(row, 1)},
            {"name", result.str(row, 2)},
            {"osFamily", result.str(row, 3)},
            {"version", result.str(row, 4)},
            {"active", result.boolean(row, 5)}};
}

json flavor_row(infra::Result& result, int row) {
    return {{"id", std::stoll(result.str(row, 0))},
            {"name", result.str(row, 1)},
            {"vcpu", result.i64(row, 2)},
            {"memoryMb", result.i64(row, 3)},
            {"diskGb", result.i64(row, 4)},
            {"active", result.boolean(row, 5)}};
}

bool valid_image_reference(const std::string& value) {
    return !value.empty() && value.size() <= 128 && value.find('/') == std::string::npos &&
           value.find('\\') == std::string::npos &&
           value.size() > 6 && value.compare(value.size() - 6, 6, ".qcow2") == 0;
}

// Query helpers for the optional integer fields of a PATCH body. `present`
// tells an absent field (leave unchanged) from a malformed one (400).
struct IntField {
    bool present{false};
    bool valid{true};
    long long value{0};
};

IntField int_field(const json& body, const char* key, long long minimum, long long maximum) {
    IntField field;
    if (!body.contains(key) || body[key].is_null()) return field;
    field.present = true;
    const auto& value = body[key];
    if (value.is_number_integer()) {
        field.value = value.get<long long>();
    } else if (value.is_number_unsigned()) {
        const auto raw = value.get<unsigned long long>();
        if (raw > static_cast<unsigned long long>(maximum)) {
            field.valid = false;
            return field;
        }
        field.value = static_cast<long long>(raw);
    } else {
        field.valid = false;
        return field;
    }
    if (field.value < minimum || field.value > maximum) field.valid = false;
    return field;
}

struct BoolField {
    bool present{false};
    bool valid{true};
    bool value{false};
};

BoolField bool_field(const json& body, const char* key) {
    BoolField field;
    if (!body.contains(key) || body[key].is_null()) return field;
    field.present = true;
    if (!body[key].is_boolean()) {
        field.valid = false;
        return field;
    }
    field.value = body[key].get<bool>();
    return field;
}

const std::map<std::string, long long> kDefaultQuotas = {
    {"VCPU", 16}, {"MEMORY_MB", 32768}, {"DISK_GB", 500}, {"INSTANCE", 10}};

json quota_items(infra::Connection& db, long long project_id) {
    auto result = db.exec(
        "SELECT q.resource,q.limit_value,"
        "COALESCE((SELECT sum(r.amount) FROM resource_reservations r "
        "  WHERE r.project_id=q.project_id AND r.resource=q.resource "
        "  AND r.status IN ('HELD','COMMITTED')),0) "
        "FROM quotas q WHERE q.project_id=$1::bigint ORDER BY q.resource",
        {std::to_string(project_id)});
    json items = json::array();
    for (int i = 0; i < result.row_count(); ++i) {
        const long long limit = result.i64(i, 1);
        const long long used = result.i64(i, 2);
        items.push_back({{"resource", result.str(i, 0)},
                         {"limit", limit},
                         {"used", used},
                         {"available", limit - used}});
    }
    return items;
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

    // --- Projects ---------------------------------------------------------

    app().registerHandler(
        "/api/v1/admin/projects",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!require_staff(runtime, request, callback, correlation)) return;
            const std::string query = trim(query_param(request, "query"));

            auto db = runtime.db();
            auto result = db.exec(
                "SELECT p.id::text,p.name,p.status,p.created_at::text,"
                "(SELECT count(*) FROM project_members pm WHERE pm.project_id=p.id),"
                "(SELECT count(*) FROM orders o WHERE o.project_id=p.id),"
                "COALESCE((SELECT u.email FROM project_members pm JOIN users u ON u.id=pm.user_id "
                "  WHERE pm.project_id=p.id AND pm.role_code='OWNER' "
                "  ORDER BY pm.joined_at LIMIT 1),'') "
                "FROM projects p "
                "WHERE ($1='' OR p.name ILIKE '%' || $1 || '%') "
                "ORDER BY p.status='ACTIVE' DESC, p.name LIMIT 500",
                {query});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(project_row(result, i));
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/projects",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto name = string_field(*body, "name", 120);
            if (!name.present || !name.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "name must be 1-120 characters",
                                        correlation));
                return;
            }
            const auto owner_email = string_field(*body, "ownerEmail", 254);
            if (!owner_email.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "ownerEmail must be 1-254 characters",
                                        correlation));
                return;
            }

            std::map<std::string, long long> quotas = kDefaultQuotas;
            if (body->contains("quotas") && !(*body)["quotas"].is_null()) {
                std::string message;
                if (!(*body)["quotas"].is_object() ||
                    !read_quota_limits((*body)["quotas"], quotas, message)) {
                    callback(error_response(400, "VALIDATION_ERROR",
                                            message.empty() ? "quotas must be an object" : message,
                                            correlation));
                    return;
                }
            }

            auto db = runtime.db();
            if (project_name_taken(db, name.value)) {
                callback(error_response(409, "PROJECT_EXISTS", "A project with this name already exists",
                                        correlation));
                return;
            }

            infra::Transaction transaction(db);
            std::optional<std::string> owner_id;
            if (owner_email.present) {
                auto owner = db.exec("SELECT id::text FROM users WHERE lower(email)=lower($1) AND status='ACTIVE'",
                                     {owner_email.value});
                if (owner.empty()) {
                    callback(error_response(404, "USER_NOT_FOUND", "Owner account does not exist",
                                            correlation));
                    return;
                }
                owner_id = owner.str(0, 0);
            }

            infra::Result created;
            try {
                created = db.exec(
                    "INSERT INTO projects(name,status,created_by) VALUES($1,'ACTIVE',$2::bigint) "
                    "RETURNING id::text,name,status,created_at::text",
                    {name.value, owner_id ? *owner_id : actor->id});
            } catch (const infra::DbError& error) {
                if (is_duplicate_key(error)) {
                    callback(error_response(409, "PROJECT_EXISTS",
                                            "A project with this name already exists", correlation));
                    return;
                }
                throw;
            }
            const long long project_id = std::stoll(created.str(0, 0));
            for (const auto& [resource, limit] : quotas) {
                db.exec("INSERT INTO quotas(project_id,resource,limit_value) "
                        "VALUES($1::bigint,$2,$3::bigint) "
                        "ON CONFLICT (project_id,resource) DO UPDATE SET limit_value=EXCLUDED.limit_value",
                        {std::to_string(project_id), resource, std::to_string(limit)});
            }
            if (owner_id) {
                db.exec("INSERT INTO project_members(project_id,user_id,role_code) "
                        "VALUES($1::bigint,$2::bigint,'OWNER') ON CONFLICT (project_id,user_id) "
                        "DO UPDATE SET role_code='OWNER'",
                        {std::to_string(project_id), *owner_id});
            }
            write_audit(db, *actor, project_id, "PROJECT_CREATED", "PROJECT", std::to_string(project_id),
                        correlation, {{"name", name.value}, {"ownerEmail", owner_email.value}});
            transaction.commit();

            callback(json_response(201, {{"id", project_id},
                                         {"name", created.str(0, 1)},
                                         {"status", created.str(0, 2)},
                                         {"createdAt", created.str(0, 3)},
                                         {"ownerEmail", owner_email.value},
                                         {"quotas", quota_items(db, project_id)}}));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/admin/projects/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto project_id = parse_id(raw_id);
            if (!project_id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto name = string_field(*body, "name", 120);
            const bool has_status = body->contains("status") && !(*body)["status"].is_null();
            if (!name.present && !has_status) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "Provide at least one of name or status", correlation));
                return;
            }
            if (name.present && !name.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "name must be 1-120 characters",
                                        correlation));
                return;
            }
            std::string status;
            if (has_status) {
                if (!(*body)["status"].is_string() ||
                    !valid_project_status((*body)["status"].get<std::string>())) {
                    callback(error_response(400, "VALIDATION_ERROR",
                                            "status must be ACTIVE, SUSPENDED or ARCHIVED", correlation));
                    return;
                }
                status = (*body)["status"].get<std::string>();
            }

            auto db = runtime.db();
            if (!project_exists(db, *project_id)) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            if (name.present && project_name_taken(db, name.value, *project_id)) {
                callback(error_response(409, "PROJECT_EXISTS", "A project with this name already exists",
                                        correlation));
                return;
            }

            infra::Transaction transaction(db);
            infra::Result updated;
            try {
                updated = db.exec(
                    "UPDATE projects SET name=COALESCE($2,name),status=COALESCE($3,status),"
                    "updated_at=now() WHERE id=$1::bigint "
                    "RETURNING id::text,name,status,created_at::text,"
                    "(SELECT count(*) FROM project_members pm WHERE pm.project_id=projects.id),"
                    "(SELECT count(*) FROM orders o WHERE o.project_id=projects.id),"
                    "COALESCE((SELECT u.email FROM project_members pm JOIN users u ON u.id=pm.user_id "
                    "  WHERE pm.project_id=projects.id AND pm.role_code='OWNER' "
                    "  ORDER BY pm.joined_at LIMIT 1),'')",
                    {std::to_string(*project_id),
                     name.present ? std::optional<std::string>(name.value) : std::nullopt,
                     has_status ? std::optional<std::string>(status) : std::nullopt});
            } catch (const infra::DbError& error) {
                if (is_duplicate_key(error)) {
                    callback(error_response(409, "PROJECT_EXISTS",
                                            "A project with this name already exists", correlation));
                    return;
                }
                throw;
            }
            write_audit(db, *actor, *project_id, "PROJECT_UPDATED", "PROJECT", std::to_string(*project_id),
                        correlation, {{"name", name.present ? json(name.value) : json(nullptr)},
                                      {"status", has_status ? json(status) : json(nullptr)}});
            transaction.commit();
            callback(json_response(200, project_row(updated, 0)));
        }),
        {Patch});

    // --- Project members --------------------------------------------------

    app().registerHandler(
        "/api/v1/admin/projects/{1}/members",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            if (!require_staff(runtime, request, callback, correlation)) return;
            const auto project_id = parse_id(raw_id);
            if (!project_id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            auto db = runtime.db();
            if (!project_exists(db, *project_id)) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            auto result = db.exec(
                "SELECT pm.user_id::text,u.email,u.display_name,pm.role_code,pm.joined_at::text "
                "FROM project_members pm JOIN users u ON u.id=pm.user_id "
                "WHERE pm.project_id=$1::bigint "
                "ORDER BY CASE pm.role_code WHEN 'OWNER' THEN 0 WHEN 'MEMBER' THEN 1 ELSE 2 END,u.email",
                {std::to_string(*project_id)});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                items.push_back({{"userId", result.str(i, 0)},
                                 {"email", result.str(i, 1)},
                                 {"displayName", result.str(i, 2)},
                                 {"role", result.str(i, 3)},
                                 {"joinedAt", result.str(i, 4)}});
            }
            callback(json_response(200, {{"projectId", *project_id}, {"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/projects/{1}/members/{2}",
        guarded_path2(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_project, std::string raw_user) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto project_id = parse_id(raw_project);
            const auto user_id = parse_id(raw_user);
            if (!project_id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            if (!user_id) {
                callback(error_response(404, "USER_NOT_FOUND", "Account does not exist", correlation));
                return;
            }

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const std::string role = body->value("role", "");
            if (!valid_member_role(role)) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "role must be OWNER, MEMBER or VIEWER", correlation));
                return;
            }

            auto db = runtime.db();
            if (!project_exists(db, *project_id)) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            auto user = db.exec("SELECT email,status FROM users WHERE id=$1::bigint",
                                {std::to_string(*user_id)});
            if (user.empty()) {
                callback(error_response(404, "USER_NOT_FOUND", "Account does not exist", correlation));
                return;
            }
            if (user.str(0, 1) != "ACTIVE") {
                callback(error_response(409, "USER_DISABLED", "Account is disabled", correlation));
                return;
            }

            auto existing = db.exec(
                "SELECT role_code FROM project_members WHERE project_id=$1::bigint AND user_id=$2::bigint",
                {std::to_string(*project_id), std::to_string(*user_id)});
            const bool is_member = !existing.empty();
            const std::string previous = is_member ? existing.str(0, 0) : std::string();
            if (is_member && previous == role) {
                callback(json_response(200, {{"projectId", *project_id},
                                             {"userId", std::to_string(*user_id)},
                                             {"email", user.str(0, 0)},
                                             {"role", role},
                                             {"changed", false}}));
                return;
            }
            if (is_member && previous == "OWNER" && role != "OWNER") {
                auto owners = db.exec(
                    "SELECT count(*) FROM project_members WHERE project_id=$1::bigint AND role_code='OWNER'",
                    {std::to_string(*project_id)});
                if (owners.i64(0, 0) <= 1) {
                    callback(error_response(409, "LAST_OWNER",
                                            "The project must keep at least one OWNER", correlation));
                    return;
                }
            }

            infra::Transaction transaction(db);
            db.exec("INSERT INTO project_members(project_id,user_id,role_code) "
                    "VALUES($1::bigint,$2::bigint,$3) "
                    "ON CONFLICT (project_id,user_id) DO UPDATE SET role_code=EXCLUDED.role_code",
                    {std::to_string(*project_id), std::to_string(*user_id), role});
            write_audit(db, *actor, *project_id,
                        is_member ? "PROJECT_MEMBER_ROLE_CHANGED" : "PROJECT_MEMBER_GRANTED", "USER",
                        std::to_string(*user_id), correlation,
                        {{"email", user.str(0, 0)}, {"role", role}, {"previousRole", previous}});
            transaction.commit();

            callback(json_response(200, {{"projectId", *project_id},
                                         {"userId", std::to_string(*user_id)},
                                         {"email", user.str(0, 0)},
                                         {"role", role},
                                         {"changed", true}}));
        }),
        {Put});

    app().registerHandler(
        "/api/v1/admin/projects/{1}/members/{2}",
        guarded_path2(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_project, std::string raw_user) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto project_id = parse_id(raw_project);
            const auto user_id = parse_id(raw_user);
            if (!project_id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            if (!user_id) {
                callback(error_response(404, "USER_NOT_FOUND", "Account does not exist", correlation));
                return;
            }
            auto db = runtime.db();
            auto existing = db.exec(
                "SELECT pm.role_code,u.email FROM project_members pm JOIN users u ON u.id=pm.user_id "
                "WHERE pm.project_id=$1::bigint AND pm.user_id=$2::bigint",
                {std::to_string(*project_id), std::to_string(*user_id)});
            if (existing.empty()) {
                callback(error_response(404, "MEMBER_NOT_FOUND", "Account is not a member of this project",
                                        correlation));
                return;
            }
            if (existing.str(0, 0) == "OWNER") {
                auto owners = db.exec(
                    "SELECT count(*) FROM project_members WHERE project_id=$1::bigint AND role_code='OWNER'",
                    {std::to_string(*project_id)});
                if (owners.i64(0, 0) <= 1) {
                    callback(error_response(409, "LAST_OWNER",
                                            "The project must keep at least one OWNER", correlation));
                    return;
                }
            }

            infra::Transaction transaction(db);
            db.exec("DELETE FROM project_members WHERE project_id=$1::bigint AND user_id=$2::bigint",
                    {std::to_string(*project_id), std::to_string(*user_id)});
            write_audit(db, *actor, *project_id, "PROJECT_MEMBER_REMOVED", "USER",
                        std::to_string(*user_id), correlation,
                        {{"email", existing.str(0, 1)}, {"role", existing.str(0, 0)}});
            transaction.commit();
            callback(no_content());
        }),
        {Delete});

    // --- Quotas -----------------------------------------------------------

    app().registerHandler(
        "/api/v1/admin/projects/{1}/quotas",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            if (!require_staff(runtime, request, callback, correlation)) return;
            const auto project_id = parse_id(raw_id);
            auto db = runtime.db();
            if (!project_id || !project_exists(db, *project_id)) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            callback(json_response(200, {{"projectId", *project_id},
                                         {"items", quota_items(db, *project_id)}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/projects/{1}/quotas",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto project_id = parse_id(raw_id);
            if (!project_id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            if (!body->is_object() || body->empty()) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "Provide quota limits as {\"VCPU\": 16, ...}", correlation));
                return;
            }
            std::map<std::string, long long> limits;
            std::string message;
            if (!read_quota_limits(*body, limits, message)) {
                callback(error_response(400, "VALIDATION_ERROR", message, correlation));
                return;
            }

            auto db = runtime.db();
            if (!project_exists(db, *project_id)) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }
            auto used_rows = db.exec(
                "SELECT r.resource,COALESCE(sum(r.amount),0) FROM resource_reservations r "
                "WHERE r.project_id=$1::bigint AND r.status IN ('HELD','COMMITTED') GROUP BY r.resource",
                {std::to_string(*project_id)});
            std::map<std::string, long long> used;
            for (int i = 0; i < used_rows.row_count(); ++i) used[used_rows.str(i, 0)] = used_rows.i64(i, 1);
            for (const auto& [resource, limit] : limits) {
                if (used[resource] > limit) {
                    callback(error_response(409, "QUOTA_BELOW_USAGE",
                                            "Limit for " + resource + " is below current usage", correlation,
                                            {{"resource", resource},
                                             {"used", used[resource]},
                                             {"limit", limit}}));
                    return;
                }
            }

            infra::Transaction transaction(db);
            for (const auto& [resource, limit] : limits) {
                db.exec("INSERT INTO quotas(project_id,resource,limit_value) "
                        "VALUES($1::bigint,$2,$3::bigint) "
                        "ON CONFLICT (project_id,resource) "
                        "DO UPDATE SET limit_value=EXCLUDED.limit_value,updated_at=now()",
                        {std::to_string(*project_id), resource, std::to_string(limit)});
            }
            write_audit(db, *actor, *project_id, "PROJECT_QUOTAS_UPDATED", "PROJECT",
                        std::to_string(*project_id), correlation, json(limits));
            transaction.commit();
            callback(json_response(200, {{"projectId", *project_id},
                                         {"items", quota_items(db, *project_id)}}));
        }),
        {Patch});

    // --- Accounts lookup (used by the member form) -----------------------

    app().registerHandler(
        "/api/v1/admin/users",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!require_admin(runtime, request, callback, correlation)) return;
            const std::string query = trim(query_param(request, "query"));
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT u.id::text,u.email,u.display_name,u.status,"
                "COALESCE((SELECT json_agg(r.code ORDER BY r.code) FROM user_roles ur "
                "  JOIN roles r ON r.id=ur.role_id WHERE ur.user_id=u.id),'[]'::json)::text "
                "FROM users u "
                "WHERE ($1='' OR u.email ILIKE '%' || $1 || '%' OR u.display_name ILIKE '%' || $1 || '%') "
                "ORDER BY u.email LIMIT 50",
                {query});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                items.push_back({{"id", result.str(i, 0)},
                                 {"email", result.str(i, 1)},
                                 {"displayName", result.str(i, 2)},
                                 {"status", result.str(i, 3)},
                                 {"roles", json::parse(result.str(i, 4))}});
            }
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/roles",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!require_admin(runtime, request, callback, correlation)) return;
            auto db = runtime.db();
            auto result = db.exec("SELECT code,name FROM roles ORDER BY code");
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i)
                items.push_back({{"code", result.str(i, 0)}, {"name", result.str(i, 1)}});
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    // PATCH touches only the fields the body names. Disabling revokes every
    // refresh token and is refused for the acting admin. Account administration
    // is serialized by a transaction-scoped advisory lock: locking just the
    // target row is not enough, because two admins demoting each other would
    // both see the other as a remaining active ADMIN and commit, leaving none.
    app().registerHandler(
        "/api/v1/admin/users/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto user_id = parse_id(raw_id);
            if (!user_id) {
                callback(error_response(404, "USER_NOT_FOUND", "Account does not exist", correlation));
                return;
            }

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const bool has_roles = body->contains("roles");
            const bool has_status = body->contains("status");
            if (!has_roles && !has_status) {
                callback(error_response(400, "VALIDATION_ERROR", "roles or status is required", correlation));
                return;
            }

            std::vector<std::string> roles;
            if (has_roles) {
                const auto& raw_roles = (*body)["roles"];
                if (!raw_roles.is_array() || raw_roles.empty()) {
                    callback(error_response(400, "VALIDATION_ERROR",
                                            "roles must be a non-empty array of role codes", correlation));
                    return;
                }
                for (const auto& item : raw_roles) {
                    const std::string code = item.is_string() ? trim(item.get<std::string>()) : std::string();
                    if (!valid_global_role(code)) {
                        callback(error_response(400, "VALIDATION_ERROR", "Unsupported role: " + code,
                                                correlation));
                        return;
                    }
                    if (!has_code(roles, code)) roles.push_back(code);
                }
            }

            std::string status;
            if (has_status) {
                status = (*body)["status"].is_string() ? trim((*body)["status"].get<std::string>())
                                                       : std::string();
                if (status != "ACTIVE" && status != "DISABLED") {
                    callback(error_response(400, "VALIDATION_ERROR", "status must be ACTIVE or DISABLED",
                                            correlation));
                    return;
                }
            }

            auto db = runtime.db();
            infra::Transaction transaction(db);
            // Same key for every account change, released by COMMIT/ROLLBACK.
            db.exec("SELECT pg_advisory_xact_lock($1::bigint)", {"508145535348"});
            auto target = db.exec("SELECT email,display_name,status FROM users WHERE id=$1::bigint FOR UPDATE",
                                  {std::to_string(*user_id)});
            if (target.empty()) {
                callback(error_response(404, "USER_NOT_FOUND", "Account does not exist", correlation));
                return;
            }
            auto granted = db.exec(
                "SELECT r.code FROM roles r JOIN user_roles ur ON ur.role_id=r.id "
                "WHERE ur.user_id=$1::bigint ORDER BY r.code",
                {std::to_string(*user_id)});
            std::vector<std::string> current_roles;
            for (int i = 0; i < granted.row_count(); ++i) current_roles.push_back(granted.str(i, 0));

            const std::string current_status = target.str(0, 2);
            const bool disabling = has_status && status == "DISABLED" && current_status != "DISABLED";
            if (disabling && actor->id == std::to_string(*user_id)) {
                callback(error_response(409, "SELF_DISABLE_FORBIDDEN",
                                        "An administrator cannot disable their own account", correlation));
                return;
            }

            const std::vector<std::string>& next_roles = has_roles ? roles : current_roles;
            const std::string next_status = has_status ? status : current_status;
            const bool admin_now = current_status == "ACTIVE" && has_code(current_roles, "ADMIN");
            const bool admin_after = next_status == "ACTIVE" && has_code(next_roles, "ADMIN");
            if (admin_now && !admin_after) {
                auto others = db.exec(
                    "SELECT count(*) FROM users u JOIN user_roles ur ON ur.user_id=u.id "
                    "JOIN roles r ON r.id=ur.role_id "
                    "WHERE r.code='ADMIN' AND u.status='ACTIVE' AND u.id<>$1::bigint",
                    {std::to_string(*user_id)});
                if (others.i64(0, 0) == 0) {
                    callback(error_response(409, "LAST_ADMIN", "At least one active ADMIN must remain",
                                            correlation));
                    return;
                }
            }

            int revoked = 0;
            if (has_roles) {
                db.exec("DELETE FROM user_roles WHERE user_id=$1::bigint", {std::to_string(*user_id)});
                for (const auto& code : roles)
                    db.exec("INSERT INTO user_roles(user_id,role_id) SELECT $1::bigint,id FROM roles "
                            "WHERE code=$2",
                            {std::to_string(*user_id), code});
                write_audit(db, *actor, std::nullopt, "USER_ROLES_UPDATED", "USER", std::to_string(*user_id),
                            correlation, {{"previous", current_roles}, {"roles", roles}});
            }
            if (has_status && status != current_status) {
                db.exec("UPDATE users SET status=$2,updated_at=now() WHERE id=$1::bigint",
                        {std::to_string(*user_id), status});
                if (status == "DISABLED") {
                    auto tokens = db.exec("UPDATE refresh_tokens SET revoked_at=now() "
                                          "WHERE user_id=$1::bigint AND revoked_at IS NULL RETURNING id",
                                          {std::to_string(*user_id)});
                    revoked = tokens.row_count();
                }
                write_audit(db, *actor, std::nullopt, "USER_STATUS_UPDATED", "USER", std::to_string(*user_id),
                            correlation, {{"from", current_status}, {"to", status},
                                         {"revokedTokens", revoked}});
            }
            transaction.commit();

            auto refreshed = db.exec(
                "SELECT u.id::text,u.email,u.display_name,u.status,"
                "COALESCE((SELECT json_agg(r.code ORDER BY r.code) FROM user_roles ur "
                "  JOIN roles r ON r.id=ur.role_id WHERE ur.user_id=u.id),'[]'::json)::text "
                "FROM users u WHERE u.id=$1::bigint",
                {std::to_string(*user_id)});
            callback(json_response(200, {{"id", refreshed.str(0, 0)},
                                         {"email", refreshed.str(0, 1)},
                                         {"displayName", refreshed.str(0, 2)},
                                         {"status", refreshed.str(0, 3)},
                                         {"roles", json::parse(refreshed.str(0, 4))}}));
        }),
        {Patch});

    // --- Catalog: images --------------------------------------------------

    app().registerHandler(
        "/api/v1/admin/catalog/images",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!require_staff(runtime, request, callback, correlation)) return;
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT id::text,provider_image_id,name,os_family,version,active FROM images "
                "ORDER BY active DESC,name");
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(image_row(result, i));
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/catalog/images",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto provider = string_field(*body, "providerImageId", 128);
            const auto name = string_field(*body, "name", 120);
            const auto os_family = string_field(*body, "osFamily", 48);
            const auto version = string_field(*body, "version", 48);
            if (!provider.present || !valid_image_reference(provider.value)) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "providerImageId must be a .qcow2 filename without directories",
                                        correlation));
                return;
            }
            if (!name.present || !name.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "name must be 1-120 characters",
                                        correlation));
                return;
            }
            if (!os_family.present || !os_family.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "osFamily must be 1-48 characters",
                                        correlation));
                return;
            }
            if (!version.present || !version.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "version must be 1-48 characters",
                                        correlation));
                return;
            }

            auto db = runtime.db();
            auto duplicate = db.exec("SELECT 1 FROM images WHERE provider_image_id=$1", {provider.value});
            if (!duplicate.empty()) {
                callback(error_response(409, "IMAGE_EXISTS",
                                        "An image with this provider reference already exists", correlation));
                return;
            }

            infra::Transaction transaction(db);
            infra::Result created;
            try {
                created = db.exec(
                    "INSERT INTO images(provider_image_id,name,os_family,version) "
                    "VALUES($1,$2,$3,$4) "
                    "RETURNING id::text,provider_image_id,name,os_family,version,active",
                    {provider.value, name.value, os_family.value, version.value});
            } catch (const infra::DbError& error) {
                if (is_duplicate_key(error)) {
                    callback(error_response(409, "IMAGE_EXISTS",
                                            "An image with this provider reference already exists",
                                            correlation));
                    return;
                }
                throw;
            }
            write_audit(db, *actor, std::nullopt, "IMAGE_CREATED", "IMAGE", created.str(0, 0), correlation,
                        {{"name", name.value}, {"providerImageId", provider.value}});
            transaction.commit();
            callback(json_response(201, image_row(created, 0)));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/admin/catalog/images/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto image_id = parse_id(raw_id);
            if (!image_id) {
                callback(error_response(404, "IMAGE_NOT_FOUND", "Image does not exist", correlation));
                return;
            }
            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto name = string_field(*body, "name", 120);
            const auto os_family = string_field(*body, "osFamily", 48);
            const auto version = string_field(*body, "version", 48);
            const auto active = bool_field(*body, "active");
            if (!name.present && !os_family.present && !version.present && !active.present) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "Provide at least one of name, osFamily, version or active",
                                        correlation));
                return;
            }
            if ((name.present && !name.valid) || (os_family.present && !os_family.valid) ||
                (version.present && !version.valid)) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "name must be 1-120 characters, osFamily and version 1-48 "
                                        "characters",
                                        correlation));
                return;
            }
            if (!active.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "active must be a boolean", correlation));
                return;
            }
            auto db = runtime.db();
            auto exists = db.exec("SELECT 1 FROM images WHERE id=$1::bigint", {std::to_string(*image_id)});
            if (exists.empty()) {
                callback(error_response(404, "IMAGE_NOT_FOUND", "Image does not exist", correlation));
                return;
            }

            infra::Transaction transaction(db);
            auto updated = db.exec(
                "UPDATE images SET name=COALESCE($2,name),os_family=COALESCE($3,os_family),"
                "version=COALESCE($4,version),active=COALESCE($5::boolean,active),updated_at=now() "
                "WHERE id=$1::bigint "
                "RETURNING id::text,provider_image_id,name,os_family,version,active",
                {std::to_string(*image_id),
                 name.present ? std::optional<std::string>(name.value) : std::nullopt,
                 os_family.present ? std::optional<std::string>(os_family.value) : std::nullopt,
                 version.present ? std::optional<std::string>(version.value) : std::nullopt,
                 active.present ? std::optional<std::string>(active.value ? "true" : "false")
                                : std::nullopt});
            write_audit(db, *actor, std::nullopt, "IMAGE_UPDATED", "IMAGE", std::to_string(*image_id),
                        correlation,
                        {{"active", active.present ? json(active.value) : json(nullptr)}});
            transaction.commit();
            callback(json_response(200, image_row(updated, 0)));
        }),
        {Patch});

    app().registerHandler(
        "/api/v1/admin/catalog/images/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto image_id = parse_id(raw_id);
            if (!image_id) {
                callback(error_response(404, "IMAGE_NOT_FOUND", "Image does not exist", correlation));
                return;
            }
            auto db = runtime.db();
            auto exists = db.exec("SELECT name FROM images WHERE id=$1::bigint", {std::to_string(*image_id)});
            if (exists.empty()) {
                callback(error_response(404, "IMAGE_NOT_FOUND", "Image does not exist", correlation));
                return;
            }
            infra::Transaction transaction(db);
            db.exec("UPDATE images SET active=false,updated_at=now() WHERE id=$1::bigint",
                    {std::to_string(*image_id)});
            write_audit(db, *actor, std::nullopt, "IMAGE_DEACTIVATED", "IMAGE", std::to_string(*image_id),
                        correlation, {{"name", exists.str(0, 0)}});
            transaction.commit();
            callback(no_content());
        }),
        {Delete});

    // --- Catalog: flavors -------------------------------------------------

    app().registerHandler(
        "/api/v1/admin/catalog/flavors",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!require_staff(runtime, request, callback, correlation)) return;
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT id::text,name,vcpu,memory_mb,disk_gb,active FROM flavors "
                "ORDER BY active DESC,vcpu,memory_mb");
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) items.push_back(flavor_row(result, i));
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/admin/catalog/flavors",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto name = string_field(*body, "name", 80);
            if (!name.present || !name.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "name must be 1-80 characters",
                                        correlation));
                return;
            }
            const auto vcpu = int_field(*body, "vcpu", 1, 256);
            const auto memory = int_field(*body, "memoryMb", 128, 1048576);
            const auto disk = int_field(*body, "diskGb", 1, 65536);
            if (!vcpu.present || !memory.present || !disk.present) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "vcpu, memoryMb and diskGb are required", correlation));
                return;
            }
            if (!vcpu.valid || !memory.valid || !disk.valid) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "vcpu must be 1-256, memoryMb 128-1048576, diskGb 1-65536",
                                        correlation));
                return;
            }

            auto db = runtime.db();
            auto duplicate = db.exec("SELECT 1 FROM flavors WHERE lower(name)=lower($1)", {name.value});
            if (!duplicate.empty()) {
                callback(error_response(409, "FLAVOR_EXISTS",
                                        "A flavor with this name already exists", correlation));
                return;
            }

            infra::Transaction transaction(db);
            infra::Result created;
            try {
                created = db.exec(
                    "INSERT INTO flavors(name,vcpu,memory_mb,disk_gb) VALUES($1,$2::int,$3::int,$4::int) "
                    "RETURNING id::text,name,vcpu,memory_mb,disk_gb,active",
                    {name.value, std::to_string(vcpu.value), std::to_string(memory.value),
                     std::to_string(disk.value)});
            } catch (const infra::DbError& error) {
                if (is_duplicate_key(error)) {
                    callback(error_response(409, "FLAVOR_EXISTS",
                                            "A flavor with this name already exists", correlation));
                    return;
                }
                throw;
            }
            write_audit(db, *actor, std::nullopt, "FLAVOR_CREATED", "FLAVOR", created.str(0, 0),
                        correlation,
                        {{"name", name.value},
                         {"vcpu", vcpu.value},
                         {"memoryMb", memory.value},
                         {"diskGb", disk.value}});
            transaction.commit();
            callback(json_response(201, flavor_row(created, 0)));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/admin/catalog/flavors/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto flavor_id = parse_id(raw_id);
            if (!flavor_id) {
                callback(error_response(404, "FLAVOR_NOT_FOUND", "Flavor does not exist", correlation));
                return;
            }
            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const auto name = string_field(*body, "name", 80);
            const auto vcpu = int_field(*body, "vcpu", 1, 256);
            const auto memory = int_field(*body, "memoryMb", 128, 1048576);
            const auto disk = int_field(*body, "diskGb", 1, 65536);
            const auto active = bool_field(*body, "active");
            if (!name.present && !vcpu.present && !memory.present && !disk.present && !active.present) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "Provide at least one of name, vcpu, memoryMb, diskGb or active",
                                        correlation));
                return;
            }
            if (name.present && !name.valid) {
                callback(error_response(400, "VALIDATION_ERROR", "name must be 1-80 characters",
                                        correlation));
                return;
            }
            if (!vcpu.valid || !memory.valid || !disk.valid || !active.valid) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "vcpu must be 1-256, memoryMb 128-1048576, diskGb 1-65536, "
                                        "active must be a boolean",
                                        correlation));
                return;
            }
            auto db = runtime.db();
            auto exists = db.exec("SELECT 1 FROM flavors WHERE id=$1::bigint", {std::to_string(*flavor_id)});
            if (exists.empty()) {
                callback(error_response(404, "FLAVOR_NOT_FOUND", "Flavor does not exist", correlation));
                return;
            }
            if (name.present) {
                auto duplicate = db.exec("SELECT 1 FROM flavors WHERE lower(name)=lower($1) AND id<>$2::bigint",
                                         {name.value, std::to_string(*flavor_id)});
                if (!duplicate.empty()) {
                    callback(error_response(409, "FLAVOR_EXISTS",
                                            "A flavor with this name already exists", correlation));
                    return;
                }
            }

            infra::Transaction transaction(db);
            infra::Result updated;
            try {
                updated = db.exec(
                    "UPDATE flavors SET name=COALESCE($2,name),vcpu=COALESCE($3::int,vcpu),"
                    "memory_mb=COALESCE($4::int,memory_mb),disk_gb=COALESCE($5::int,disk_gb),"
                    "active=COALESCE($6::boolean,active) WHERE id=$1::bigint "
                    "RETURNING id::text,name,vcpu,memory_mb,disk_gb,active",
                    {std::to_string(*flavor_id),
                     name.present ? std::optional<std::string>(name.value) : std::nullopt,
                     vcpu.present ? std::optional<std::string>(std::to_string(vcpu.value)) : std::nullopt,
                     memory.present ? std::optional<std::string>(std::to_string(memory.value))
                                    : std::nullopt,
                     disk.present ? std::optional<std::string>(std::to_string(disk.value)) : std::nullopt,
                     active.present ? (active.value ? std::optional<std::string>("true")
                                                    : std::optional<std::string>("false"))
                                    : std::nullopt});
            } catch (const infra::DbError& error) {
                if (is_duplicate_key(error)) {
                    callback(error_response(409, "FLAVOR_EXISTS",
                                            "A flavor with this name already exists", correlation));
                    return;
                }
                throw;
            }
            write_audit(db, *actor, std::nullopt, "FLAVOR_UPDATED", "FLAVOR", std::to_string(*flavor_id),
                        correlation, {{"active", active.present ? json(active.value) : json(nullptr)}});
            transaction.commit();
            callback(json_response(200, flavor_row(updated, 0)));
        }),
        {Patch});

    app().registerHandler(
        "/api/v1/admin/catalog/flavors/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string raw_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = require_admin(runtime, request, callback, correlation);
            if (!actor) return;
            const auto flavor_id = parse_id(raw_id);
            if (!flavor_id) {
                callback(error_response(404, "FLAVOR_NOT_FOUND", "Flavor does not exist", correlation));
                return;
            }
            auto db = runtime.db();
            auto exists = db.exec("SELECT name FROM flavors WHERE id=$1::bigint",
                                  {std::to_string(*flavor_id)});
            if (exists.empty()) {
                callback(error_response(404, "FLAVOR_NOT_FOUND", "Flavor does not exist", correlation));
                return;
            }
            infra::Transaction transaction(db);
            db.exec("UPDATE flavors SET active=false WHERE id=$1::bigint", {std::to_string(*flavor_id)});
            write_audit(db, *actor, std::nullopt, "FLAVOR_DEACTIVATED", "FLAVOR",
                        std::to_string(*flavor_id), correlation, {{"name", exists.str(0, 0)}});
            transaction.commit();
            callback(no_content());
        }),
        {Delete});
}

} // namespace vmaas::api
