#include "api_common.hpp"

#include "../infra/security.hpp"

#include <algorithm>
#include <cctype>

namespace vmaas::api {
namespace {

bool valid_email(const std::string& email) {
    if (email.empty() || email.size() > 254) return false;
    const auto at = email.find('@');
    return at != std::string::npos && at > 0 && at + 1 < email.size() &&
           email.find('@', at + 1) == std::string::npos;
}

json roles_of(infra::Connection& db, const std::string& user_id) {
    json roles = json::array();
    auto result = db.exec(
        "SELECT r.code FROM roles r JOIN user_roles ur ON ur.role_id=r.id "
        "WHERE ur.user_id=$1::bigint ORDER BY r.code",
        {user_id});
    for (int i = 0; i < result.row_count(); ++i) roles.push_back(result.str(i, 0));
    return roles;
}

std::string refresh_token_from(const drogon::HttpRequestPtr& request) {
    if (const auto token = bearer_token(request)) return *token;
    std::string error;
    const auto body = parse_body(request, error);
    if (body && body->contains("refreshToken") && (*body)["refreshToken"].is_string())
        return (*body)["refreshToken"].get<std::string>();
    return {};
}

json issue_session(Runtime& runtime, infra::Connection& db, const std::string& user_id,
                   const std::optional<json>& user) {
    const std::string refresh = security::random_uuid();
    db.exec(
        "INSERT INTO refresh_tokens(user_id,token_hash,expires_at) "
        "VALUES($1::bigint,$2,now()+interval '8 hours')",
        {user_id, security::sha256_hex(refresh)});

    json body = {{"accessToken", security::sign_access_token(user_id, runtime.config.jwt_secret,
                                                             runtime.config.access_token_ttl_seconds)},
                 {"refreshToken", refresh},
                 {"tokenType", "Bearer"},
                 {"expiresIn", runtime.config.access_token_ttl_seconds}};
    if (user) body["user"] = *user;
    return body;
}

} // namespace

void register_auth_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/api/v1/auth/register",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const std::string email = body->value("email", "");
            const std::string password = body->value("password", "");
            const std::string display = body->value("displayName", "");
            if (!valid_email(email)) {
                callback(error_response(400, "VALIDATION_ERROR", "email must be a valid address", correlation));
                return;
            }
            if (password.size() < 8 || password.size() > 128) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "password must be 8-128 characters", correlation));
                return;
            }
            if (display.empty() || display.size() > 120) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "displayName must be 1-120 characters", correlation));
                return;
            }

            auto db = runtime.db();
            infra::Transaction transaction(db);
            infra::Result created;
            try {
                created = db.exec(
                    "INSERT INTO users(email,password_hash,display_name) "
                    "VALUES($1,crypt($2,gen_salt('bf')),$3) RETURNING id::text,email,display_name",
                    {email, password, display});
            } catch (const infra::DbError& error) {
                if (std::string(error.what()).find("users_email_key") != std::string::npos ||
                    std::string(error.what()).find("duplicate key") != std::string::npos) {
                    callback(error_response(409, "EMAIL_TAKEN", "Email is already registered", correlation));
                    return;
                }
                throw;
            }
            const std::string user_id = created.str(0, 0);
            db.exec("INSERT INTO user_roles(user_id,role_id) SELECT $1::bigint,id FROM roles WHERE code='USER' "
                    "ON CONFLICT DO NOTHING", {user_id});
            // projects.name is unique, while display names are not. Keep the natural
            // name when it is free and add the account id only when another project
            // already owns that name, so a duplicate display name cannot fail the
            // registration. Both variants are truncated by characters (left counts
            // characters, not bytes) to fit the VARCHAR(120) column.
            auto project = db.exec(
                "INSERT INTO projects(name,status,created_by) "
                "VALUES(left('Личный проект ' || $1,120),'ACTIVE',$2::bigint) "
                "ON CONFLICT (name) DO NOTHING RETURNING id::text",
                {display, user_id});
            if (project.empty()) {
                project = db.exec(
                    "INSERT INTO projects(name,status,created_by) "
                    "VALUES(left('Личный проект ' || $1,99) || ' #' || $2,'ACTIVE',$2::bigint) "
                    "RETURNING id::text",
                    {display, user_id});
            }
            const std::string project_id = project.str(0, 0);
            db.exec("INSERT INTO project_members(project_id,user_id,role_code) VALUES($1::bigint,$2::bigint,'OWNER')",
                    {project_id, user_id});
            db.exec(
                "INSERT INTO quotas(project_id,resource,limit_value) "
                "VALUES($1::bigint,'VCPU',16),($1::bigint,'MEMORY_MB',32768),"
                "($1::bigint,'DISK_GB',500),($1::bigint,'INSTANCE',10)",
                {project_id});

            json user = {{"id", user_id},
                         {"email", created.str(0, 1)},
                         {"displayName", created.str(0, 2)},
                         {"roles", roles_of(db, user_id)}};
            json session = issue_session(runtime, db, user_id, user);
            transaction.commit();
            callback(json_response(201, session));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/auth/login",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            const std::string email = body->value("email", "");
            const std::string password = body->value("password", "");
            if (email.empty() || password.empty()) {
                callback(error_response(400, "VALIDATION_ERROR", "email and password are required", correlation));
                return;
            }

            auto db = runtime.db();
            auto user = db.exec(
                "SELECT id::text,email,display_name FROM users "
                "WHERE email=$1 AND password_hash=crypt($2,password_hash) AND status='ACTIVE'",
                {email, password});
            if (user.empty()) {
                ++runtime.auth_failures;
                callback(error_response(401, "INVALID_CREDENTIALS", "Email or password is incorrect", correlation));
                return;
            }
            const std::string user_id = user.str(0, 0);
            json payload = {{"id", user_id},
                            {"email", user.str(0, 1)},
                            {"displayName", user.str(0, 2)},
                            {"roles", roles_of(db, user_id)}};
            callback(json_response(200, issue_session(runtime, db, user_id, payload)));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/auth/refresh",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const std::string refresh = refresh_token_from(request);
            if (refresh.empty()) {
                callback(error_response(401, "UNAUTHORIZED", "Refresh token is required", correlation));
                return;
            }
            auto db = runtime.db();
            auto session = db.exec(
                "SELECT u.id::text FROM users u JOIN refresh_tokens t ON t.user_id=u.id "
                "WHERE t.token_hash=$1 AND t.revoked_at IS NULL AND t.expires_at>now() AND u.status='ACTIVE'",
                {security::sha256_hex(refresh)});
            if (session.empty()) {
                ++runtime.auth_failures;
                callback(error_response(401, "UNAUTHORIZED", "Refresh token is not valid", correlation));
                return;
            }
            const std::string user_id = session.str(0, 0);
            infra::Transaction transaction(db);
            // Rotation: the presented token is revoked together with issuing the next pair.
            db.exec("UPDATE refresh_tokens SET revoked_at=now() WHERE token_hash=$1 AND revoked_at IS NULL",
                    {security::sha256_hex(refresh)});
            json issued = issue_session(runtime, db, user_id, std::nullopt);
            transaction.commit();
            callback(json_response(200, issued));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/auth/logout",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const std::string refresh = refresh_token_from(request);
            if (refresh.empty()) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            db.exec("UPDATE refresh_tokens SET revoked_at=now() WHERE token_hash=$1 AND revoked_at IS NULL",
                    {security::sha256_hex(refresh)});
            callback(no_content());
        }),
        {Post});

    app().registerHandler(
        "/api/v1/auth/me",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            callback(json_response(200, {{"user",
                                          {{"id", actor->id},
                                           {"email", actor->email},
                                           {"displayName", actor->display_name},
                                           {"roles", actor->roles}}}}));
        }),
        {Get});
}

} // namespace vmaas::api
