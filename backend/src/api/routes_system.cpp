#include "api_common.hpp"

#include <sstream>

namespace vmaas::api {

void register_system_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/health/live",
        [](const HttpRequestPtr&, std::function<void(const HttpResponsePtr&)>&& callback) {
            callback(json_response(200, {{"status", "ok"}, {"service", "vmaas-api"}}));
        },
        {Get});

    app().registerHandler(
        "/health/ready",
        [&runtime](const HttpRequestPtr&, std::function<void(const HttpResponsePtr&)>&& callback) {
            const bool database = runtime.pool->healthy();
            auto response = json_response(database ? 200 : 503,
                                          {{"status", database ? "ok" : "unavailable"},
                                           {"service", "vmaas-api"},
                                           {"checks", {{"database", database ? "up" : "down"}}},
                                           {"computeProvider", runtime.config.compute_provider}});
            callback(response);
        },
        {Get});

    app().registerHandler(
        "/api/v1/runtime",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (!authenticate(runtime, request)) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            callback(json_response(200, {{"computeProvider", runtime.config.compute_provider},
                                         {"metricsProvider", "prometheus"},
                                         {"apiVersion", "v1"}}));
        }),
        {Get});

    // Prometheus scrape endpoint. The exposition format is text based, so this
    // handler is intentionally outside the JSON error helper.
    app().registerHandler(
        "/metrics",
        [&runtime](const HttpRequestPtr&, std::function<void(const HttpResponsePtr&)>&& callback) {
            std::ostringstream body;
            body << "# HELP vmaas_api_http_requests_total HTTP requests handled by the API\n"
                 << "# TYPE vmaas_api_http_requests_total counter\n"
                 << "vmaas_api_http_requests_total " << runtime.http_requests.load() << "\n"
                 << "# HELP vmaas_api_http_errors_total Responses with status 400 or higher\n"
                 << "# TYPE vmaas_api_http_errors_total counter\n"
                 << "vmaas_api_http_errors_total " << runtime.http_errors.load() << "\n"
                 << "# HELP vmaas_orders_accepted_total Orders accepted for asynchronous provisioning\n"
                 << "# TYPE vmaas_orders_accepted_total counter\n"
                 << "vmaas_orders_accepted_total " << runtime.orders_accepted.load() << "\n"
                 << "# HELP vmaas_auth_failures_total Rejected authentication attempts\n"
                 << "# TYPE vmaas_auth_failures_total counter\n"
                 << "vmaas_auth_failures_total " << runtime.auth_failures.load() << "\n"
                 << "# HELP vmaas_up Whether the API can serve requests\n"
                 << "# TYPE vmaas_up gauge\n"
                 << "vmaas_up 1\n";

            try {
                auto db = runtime.db();
                auto states = db.exec("SELECT state,count(*) FROM orders GROUP BY state");
                body << "# HELP vmaas_orders Current orders by state\n"
                     << "# TYPE vmaas_orders gauge\n";
                for (int i = 0; i < states.row_count(); ++i)
                    body << "vmaas_orders{state=\"" << states.str(i, 0) << "\"} " << states.i64(i, 1) << "\n";

                auto reservations = db.exec(
                    "SELECT resource,status,COALESCE(sum(amount),0) FROM resource_reservations "
                    "GROUP BY resource,status");
                body << "# HELP vmaas_reserved_resources Reserved resources by type and status\n"
                     << "# TYPE vmaas_reserved_resources gauge\n";
                for (int i = 0; i < reservations.row_count(); ++i)
                    body << "vmaas_reserved_resources{resource=\"" << reservations.str(i, 0)
                         << "\",status=\"" << reservations.str(i, 1) << "\"} "
                         << reservations.i64(i, 2) << "\n";

                auto unpublished = db.exec(
                    "SELECT count(*) FROM outbox_events WHERE published_at IS NULL");
                body << "# HELP vmaas_outbox_unpublished Pending outbox messages\n"
                     << "# TYPE vmaas_outbox_unpublished gauge\n"
                     << "vmaas_outbox_unpublished " << unpublished.i64(0, 0) << "\n";
            } catch (const std::exception& error) {
                std::cerr << "{\"level\":\"warn\",\"service\":\"api\",\"message\":\"metrics collection failed\","
                          << "\"error\":\"" << error.what() << "\"}" << std::endl;
                body << "# HELP vmaas_up Whether the API can serve requests\n"
                     << "# TYPE vmaas_up gauge\n"
                     << "vmaas_up 1\n";
            }

            auto response = HttpResponse::newHttpResponse();
            response->setStatusCode(k200OK);
            response->setContentTypeString("text/plain; version=0.0.4; charset=utf-8");
            response->setBody(body.str());
            callback(response);
        },
        {Get});

    app().registerHandler(
        "/openapi.yaml",
        [&runtime](const HttpRequestPtr&, std::function<void(const HttpResponsePtr&)>&& callback) {
            if (runtime.openapi_yaml.empty()) {
                callback(error_response(404, "NOT_FOUND", "OpenAPI contract is not bundled with this image",
                                        ""));
                return;
            }
            auto response = HttpResponse::newHttpResponse();
            response->setStatusCode(k200OK);
            response->setContentTypeString("application/yaml; charset=utf-8");
            response->setBody(runtime.openapi_yaml);
            callback(response);
        },
        {Get});

    app().registerHandler(
        "/",
        [&runtime](const HttpRequestPtr& request, std::function<void(const HttpResponsePtr&)>&& callback) {
            const std::string correlation = correlation_id(request);
            if (runtime.config.frontend_dir.empty()) {
                callback(error_response(404, "NOT_FOUND", "Frontend bundle is not configured", correlation));
                return;
            }
            callback(HttpResponse::newFileResponse(runtime.config.frontend_dir + "/index.html"));
        },
        {Get});
}

} // namespace vmaas::api
