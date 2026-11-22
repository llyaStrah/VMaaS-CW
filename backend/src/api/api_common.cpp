#include "api_common.hpp"

#include "../infra/outbox.hpp"
#include "../infra/security.hpp"

#include <any>
#include <cctype>
#include <ctime>
#include <iostream>
#include <utility>

namespace vmaas::api {

drogon::HttpResponsePtr json_response(int status, const json& body) {
    auto response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    response->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    response->setBody(body.dump());
    return response;
}

drogon::HttpResponsePtr error_response(int status, const std::string& code, const std::string& message,
                                       const std::string& correlation_id, const json& details) {
    json body = {{"code", code}, {"message", message}};
    if (!correlation_id.empty()) body["correlationId"] = correlation_id;
    if (!details.is_null()) body["details"] = details;
    return json_response(status, body);
}

drogon::HttpResponsePtr no_content() {
    auto response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    return response;
}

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

// The correlation id is stored in UUID columns (`orders`, `audit_log`), so a
// free-form header used to surface later as a database cast error. It is
// pinned once per request: the client value when it is a UUID, otherwise a
// generated one, reused by the handler, the response header and the audit row
// alike, which keeps a body `correlationId` equal to the `X-Correlation-Id`
// header it is answered with.
std::string correlation_id(const drogon::HttpRequestPtr& request) {
    constexpr const char* kAttribute = "vmaas.correlationId";
    const auto& attributes = request->attributes();
    if (attributes->find(kAttribute)) return attributes->get<std::string>(kAttribute);
    const std::string header = request->getHeader("x-correlation-id");
    const std::string value = looks_like_uuid(header) ? header : security::random_uuid();
    attributes->insert(kAttribute, value);
    return value;
}

std::string query_param(const drogon::HttpRequestPtr& request, const std::string& name,
                        const std::string& fallback) {
    const std::string value = request->getParameter(name);
    return value.empty() ? fallback : value;
}

std::optional<std::string> bearer_token(const drogon::HttpRequestPtr& request) {
    const std::string header = request->getHeader("authorization");
    const std::string prefix = "Bearer ";
    if (header.size() <= prefix.size() || header.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
    auto token = header.substr(prefix.size());
    while (!token.empty() && (token.back() == ' ' || token.back() == '\r')) token.pop_back();
    return token.empty() ? std::nullopt : std::optional<std::string>(token);
}

std::optional<json> parse_body(const drogon::HttpRequestPtr& request, std::string& error) {
    try {
        if (request->body().empty()) return json::object();
        return json::parse(request->body());
    } catch (const json::exception&) {
        error = "Request body must be valid JSON";
        return std::nullopt;
    }
}

bool has_role(const Actor& actor, const std::string& role) {
    for (const auto& item : actor.roles)
        if (item == role) return true;
    return false;
}

std::optional<Actor> authenticate(Runtime& runtime, const drogon::HttpRequestPtr& request) {
    const auto token = bearer_token(request);
    if (!token) return std::nullopt;
    const auto claims = security::verify_access_token(*token, runtime.config.jwt_secret);
    if (!claims) return std::nullopt;

    auto db = runtime.db();
    auto result = db.exec("SELECT id::text,email,display_name FROM users WHERE id=$1::bigint AND status='ACTIVE'",
                          {claims->subject});
    if (result.empty()) return std::nullopt;

    Actor actor;
    actor.id = result.str(0, 0);
    actor.email = result.str(0, 1);
    actor.display_name = result.str(0, 2);

    auto roles = db.exec(
        "SELECT r.code FROM roles r JOIN user_roles ur ON ur.role_id=r.id "
        "WHERE ur.user_id=$1::bigint ORDER BY r.code",
        {actor.id});
    for (int i = 0; i < roles.row_count(); ++i) {
        actor.roles.push_back(roles.str(i, 0));
        if (actor.roles.back() == "ADMIN") actor.admin = true;
        if (actor.roles.back() == "OPERATOR") actor.is_operator = true;
    }
    return actor;
}

ProjectAccess project_access(infra::Connection& db, long long project_id, const Actor& actor) {
    ProjectAccess access;
    auto result = db.exec(
        "SELECT pm.role_code FROM project_members pm JOIN projects p ON p.id=pm.project_id "
        "WHERE pm.project_id=$1::bigint AND pm.user_id=$2::bigint AND p.status='ACTIVE'",
        {std::to_string(project_id), actor.id});
    if (!result.empty()) {
        access.member = true;
        access.role = result.str(0, 0);
        access.writer = access.role != "VIEWER";
    }
    return access;
}

bool ensure_project_visible(Runtime&, infra::Connection& db, long long project_id, const Actor& actor,
                            std::string& code, std::string& message) {
    auto project = db.exec("SELECT status FROM projects WHERE id=$1::bigint", {std::to_string(project_id)});
    if (project.empty()) {
        code = "PROJECT_NOT_FOUND";
        message = "Project does not exist";
        return false;
    }
    const auto access = project_access(db, project_id, actor);
    if (!access.member && !actor.staff()) {
        // Deliberately identical to "not found" so membership cannot be probed.
        code = "PROJECT_NOT_FOUND";
        message = "Project does not exist";
        return false;
    }
    if (project.str(0, 0) != "ACTIVE") {
        code = "PROJECT_INACTIVE";
        message = "Project is not active";
        return false;
    }
    return true;
}

void write_audit(infra::Connection& db, const Actor& actor, const std::optional<long long>& project_id,
                 const std::string& action, const std::string& object_type,
                 const std::string& object_id, const std::string& correlation, const json& details) {
    const std::string project = project_id ? std::to_string(*project_id) : std::string();
    // The column is a UUID: anything else is dropped instead of failing the insert.
    const std::optional<std::string> correlation_value =
        looks_like_uuid(correlation) ? std::optional<std::string>(correlation) : std::nullopt;
    db.exec(
        "INSERT INTO audit_log(actor_user_id,project_id,action,object_type,object_id,correlation_id,details) "
        "VALUES($1::bigint,NULLIF($2,'')::bigint,$3,$4,$5,$6::uuid,$7::jsonb)",
        {actor.id.empty() ? std::nullopt : std::optional<std::string>(actor.id), project, action, object_type,
         object_id, correlation_value, details.dump()});
}

std::string queue_event(infra::Connection& db, const std::string& event_type,
                        const std::string& aggregate_id, const std::string& correlation_id,
                        const json& payload) {
    return infra::outbox::queue(db, event_type, aggregate_id, correlation_id, payload);
}

namespace {

// Rejected requests belong in the audit trail as well: an administrator must be
// able to see who was refused and why. 401 responses are not recorded because
// an unauthenticated caller cannot be attributed to an account.
void audit_rejection(Runtime& runtime, const drogon::HttpRequestPtr& request,
                     const drogon::HttpResponsePtr& response, const std::string& correlation) {
    try {
        Actor actor;
        if (const auto authenticated = authenticate(runtime, request)) actor = *authenticated;
        json details{{"status", static_cast<int>(response->statusCode())},
                     {"method", std::string(request->methodString())},
                     {"path", std::string(request->path())}};
        const std::string body(response->body());
        if (!body.empty() && body.size() <= 4096) {
            const auto parsed = json::parse(body, nullptr, false);
            if (!parsed.is_discarded() && parsed.contains("code") && parsed["code"].is_string())
                details["code"] = parsed["code"].get<std::string>();
        }
        // object_id is VARCHAR(128); a long path parameter must not fail the insert.
        std::string target = std::string(request->methodString()) + " " + std::string(request->path());
        if (target.size() > 128) target = target.substr(0, 128);
        auto db = runtime.db();
        write_audit(db, actor, std::nullopt, "REQUEST_REJECTED", "HTTP_REQUEST", target, correlation, details);
    } catch (const std::exception& error) {
        std::cerr << "{\"level\":\"error\",\"service\":\"api\",\"correlationId\":\"" << correlation
                  << "\",\"message\":\"audit write failed\",\"error\":\"" << error.what() << "\"}"
                  << std::endl;
    } catch (...) {
        // Auditing must never replace the response the client already earned.
    }
}

template <typename... Args>
std::function<void(const drogon::HttpRequestPtr&,
                   std::function<void(const drogon::HttpResponsePtr&)>&&, Args...)>
wrap_guarded(Runtime& runtime,
             std::function<void(const drogon::HttpRequestPtr&,
                                std::function<void(const drogon::HttpResponsePtr&)>&&, Args...)> handler) {
    return [&runtime, handler = std::move(handler)](
               const drogon::HttpRequestPtr& request,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback, Args... args) {
        ++runtime.http_requests;
        const std::string correlation = correlation_id(request);
        auto respond = [&runtime, callback, correlation, request](const drogon::HttpResponsePtr& response) {
            const int status = static_cast<int>(response->statusCode());
            if (status >= 400) ++runtime.http_errors;
            if (status == 403 || status == 404 || status == 409) {
                // The handler may still hold a transaction that locks the acting
                // user's row (PATCH /admin/users does). Auditing from another
                // connection would then wait for that lock, so the record is
                // written after the response, once the handler has unwound.
                drogon::app().getLoop()->queueInLoop(
                    [&runtime, request, response, correlation]() {
                        audit_rejection(runtime, request, response, correlation);
                    });
            }
            response->addHeader("X-Correlation-Id", correlation);
            callback(response);
        };
        try {
            // A copy stays valid in the catch blocks: moving respond into the
            // handler would leave an empty std::function behind, and a DbError
            // thrown by the handler would then surface as bad_function_call.
            handler(request, respond, std::move(args)...);
        } catch (const infra::DbError& error) {
            std::cerr << "{\"level\":\"error\",\"service\":\"api\",\"correlationId\":\"" << correlation
                      << "\",\"message\":\"database error\",\"error\":\"" << error.what() << "\"}"
                      << std::endl;
            respond(error_response(500, "DB_ERROR", "The request could not be completed", correlation));
        } catch (const std::exception& error) {
            std::cerr << "{\"level\":\"error\",\"service\":\"api\",\"correlationId\":\"" << correlation
                      << "\",\"message\":\"unhandled error\",\"error\":\"" << error.what() << "\"}"
                      << std::endl;
            respond(error_response(500, "INTERNAL_ERROR", "Unexpected server error", correlation));
        }
    };
}
} // namespace

Handler guarded(Runtime& runtime, Handler handler) {
    return wrap_guarded<>(runtime, std::move(handler));
}

PathHandler guarded_path(Runtime& runtime, PathHandler handler) {
    return wrap_guarded<std::string>(runtime, std::move(handler));
}

PathHandler2 guarded_path2(Runtime& runtime, PathHandler2 handler) {
    return wrap_guarded<std::string, std::string>(runtime, std::move(handler));
}

} // namespace vmaas::api
