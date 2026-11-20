#include "api_common.hpp"

#include <drogon/drogon.h>

#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>

namespace {

std::string read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

bool origin_allowed(const std::vector<std::string>& allowed, const std::string& origin) {
    for (const auto& item : allowed)
        if (item == "*" || item == origin) return true;
    return false;
}

} // namespace

int main() {
    using namespace vmaas;

    api::Runtime runtime;
    try {
        runtime.config = config::ApiConfig::load();
    } catch (const std::exception& error) {
        std::cerr << "{\"level\":\"fatal\",\"service\":\"api\",\"message\":\"" << error.what() << "\"}"
                  << std::endl;
        return 1;
    }

    auto pool = std::make_unique<infra::Pool>(runtime.config.database_url, runtime.config.pool_size);
    runtime.pool = pool.get();

    // The API keeps the identity/catalog bootstrap the demo depends on, so a
    // fresh volume always has the demo identity and the five flavors.
    {
        auto db = runtime.db();
        db.exec("CREATE EXTENSION IF NOT EXISTS pgcrypto");
        db.exec("UPDATE users SET password_hash=crypt('Demo1234!',gen_salt('bf')) "
                "WHERE id=1 AND password_hash LIKE '%placeholder%'");
        db.exec("INSERT INTO flavors(id,name,vcpu,memory_mb,disk_gb,active) OVERRIDING SYSTEM VALUE VALUES "
                "(1,'small',2,4096,40,true),(2,'medium',4,8192,80,true),(3,'large',6,12288,120,true),"
                "(4,'compute',8,16384,160,true),(5,'memory',8,32768,200,true) "
                "ON CONFLICT(id) DO UPDATE SET name=EXCLUDED.name,vcpu=EXCLUDED.vcpu,"
                "memory_mb=EXCLUDED.memory_mb,disk_gb=EXCLUDED.disk_gb,active=true");
    }

    const std::string openapi_path = config::env("OPENAPI_PATH", "/usr/local/share/vmaas/openapi.yaml");
    runtime.openapi_yaml = read_file(openapi_path);

    drogon::app().setLogLevel(trantor::Logger::kWarn);
    drogon::app().setThreadNum(runtime.config.threads);
    drogon::app().setDocumentRoot(runtime.config.frontend_dir);
    drogon::app().setFileTypes({"html", "js", "css", "svg", "png", "ico", "json", "woff2", "map"});
    drogon::app().setClientMaxBodySize(1024 * 1024);

    // CORS is limited to the configured SPA origins instead of "*". Preflight
    // requests are answered for every API path.
    drogon::app().registerPostHandlingAdvice(
        [&runtime](const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) {
            const std::string origin = request->getHeader("origin");
            if (origin.empty() || !origin_allowed(runtime.config.cors_origins, origin)) return;
            response->addHeader("Access-Control-Allow-Origin", origin);
            response->addHeader("Vary", "Origin");
            response->addHeader("Access-Control-Allow-Methods", "GET, POST, PUT, PATCH, DELETE, OPTIONS");
            response->addHeader("Access-Control-Allow-Headers",
                                "Authorization, Content-Type, Idempotency-Key, X-Correlation-Id");
            response->addHeader("Access-Control-Max-Age", "600");
        });

    drogon::app().registerHandlerViaRegex(
        "/api/v1/.*",
        [&runtime](const drogon::HttpRequestPtr& request,
                   std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
            const std::string origin = request->getHeader("origin");
            if (!origin.empty() && origin_allowed(runtime.config.cors_origins, origin)) {
                auto response = drogon::HttpResponse::newHttpResponse();
                response->setStatusCode(drogon::k204NoContent);
                response->addHeader("Access-Control-Allow-Origin", origin);
                response->addHeader("Vary", "Origin");
                response->addHeader("Access-Control-Allow-Methods", "GET, POST, PUT, PATCH, DELETE, OPTIONS");
                response->addHeader("Access-Control-Allow-Headers",
                                    "Authorization, Content-Type, Idempotency-Key, X-Correlation-Id");
                callback(response);
                return;
            }
            callback(api::error_response(403, "CORS_ORIGIN_DENIED",
                                         "The request origin is not allowed", ""));
        },
        {drogon::Options});

    api::register_auth_routes(runtime);
    api::register_catalog_routes(runtime);
    api::register_order_routes(runtime);
    api::register_vm_routes(runtime);
    api::register_admin_routes(runtime);
    api::register_system_routes(runtime);

    drogon::app().addListener("0.0.0.0", runtime.config.port);
    std::cout << "{\"level\":\"info\",\"service\":\"api\",\"message\":\"vmaas-api starting\","
              << "\"port\":" << runtime.config.port
              << ",\"computeProvider\":\"" << runtime.config.compute_provider << "\"}" << std::endl;
    drogon::app().run();
    return 0;
}
