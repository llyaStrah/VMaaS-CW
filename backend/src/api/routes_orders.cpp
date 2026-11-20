#include "api_common.hpp"

#include "../infra/security.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace vmaas::api {
namespace {

constexpr const char* kEffectiveReservations =
    "SELECT r.resource,COALESCE(sum(r.amount),0) FROM resource_reservations r "
    "WHERE r.project_id=$1::bigint AND r.status IN ('HELD','COMMITTED') GROUP BY r.resource";

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool valid_state(const std::string& state) {
    static const char* states[] = {"",         "PENDING",   "PROVISIONING", "READY",  "FAILED",
                                   "DELETING", "DELETED",   "CANCELLED",    "STARTING", "STOPPING",
                                   "STOPPED"};
    for (const char* candidate : states)
        if (state == candidate) return true;
    return false;
}

json order_summary_row(infra::Result& result, int row) {
    return {{"orderId", result.str(row, 0)},
            {"vmName", result.str(row, 1)},
            {"state", result.str(row, 2)},
            {"createdAt", result.str(row, 3)},
            {"flavor", result.str(row, 4)},
            {"image", result.str(row, 5)},
            {"correlationId", result.str(row, 6)},
            {"projectId", std::stoll(result.str(row, 7))},
            {"projectName", result.str(row, 8)}};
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

void list_orders(Runtime& runtime, const drogon::HttpRequestPtr& request,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                 const std::optional<long long>& project_filter) {
    const std::string correlation = correlation_id(request);
    const auto actor = authenticate(runtime, request);
    if (!actor) {
        callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
        return;
    }

    auto db = runtime.db();
    std::string project_scope;
    if (project_filter) {
        std::string code, message;
        if (!ensure_project_visible(runtime, db, *project_filter, *actor, code, message)) {
            callback(error_response(404, code, message, correlation));
            return;
        }
        project_scope = std::to_string(*project_filter);
    }

    const std::string state = query_param(request, "state");
    if (!valid_state(state)) {
        callback(error_response(400, "VALIDATION_ERROR", "Unsupported state filter", correlation));
        return;
    }
    const std::string from = query_param(request, "from");
    const std::string to = query_param(request, "to");

    const std::string sort = query_param(request, "sort", "createdAt,desc");
    const auto comma = sort.find(',');
    const std::string field = comma == std::string::npos ? sort : sort.substr(0, comma);
    const std::string direction = lower(comma == std::string::npos ? "desc" : sort.substr(comma + 1));
    if (direction != "asc" && direction != "desc") {
        callback(error_response(400, "VALIDATION_ERROR", "Sort direction must be asc or desc", correlation));
        return;
    }
    std::string column;
    if (field == "createdAt" || field == "created_at") column = "o.created_at";
    else if (field == "vmName" || field == "vm_name") column = "o.vm_name";
    else if (field == "state") column = "o.state";
    else {
        callback(error_response(400, "VALIDATION_ERROR", "Unsupported sort field", correlation));
        return;
    }

    long long page = 1, page_size = 20;
    try {
        page = std::max<long long>(1, std::stoll(query_param(request, "page", "1")));
        page_size = std::stoll(query_param(request, "pageSize", "20"));
    } catch (...) {
        callback(error_response(400, "VALIDATION_ERROR", "page and pageSize must be integers", correlation));
        return;
    }
    page_size = std::clamp<long long>(page_size, 1, 100);

    const std::vector<std::optional<std::string>> scope = {
        actor->id,
        actor->staff() ? "true" : "false",
        state,
        project_scope.empty() ? std::nullopt : std::optional<std::string>(project_scope),
        from.empty() ? std::nullopt : std::optional<std::string>(from),
        to.empty() ? std::nullopt : std::optional<std::string>(to)};

    const std::string where =
        " WHERE (EXISTS (SELECT 1 FROM project_members pm WHERE pm.project_id=o.project_id "
        "        AND pm.user_id=$1::bigint) OR $2::boolean) "
        "  AND ($3='' OR o.state=$3) "
        "  AND ($4::bigint IS NULL OR o.project_id=$4::bigint) "
        "  AND ($5::timestamptz IS NULL OR o.created_at >= $5::timestamptz) "
        "  AND ($6::timestamptz IS NULL OR o.created_at <= $6::timestamptz)";

    auto total = db.exec("SELECT count(*) FROM orders o" + where, scope);
    const long long total_rows = total.i64(0, 0);

    auto summary = db.exec(
        "SELECT o.state,count(*) FROM orders o" + where + " GROUP BY o.state", scope);
    json by_state = json::object();
    for (int i = 0; i < summary.row_count(); ++i) by_state[summary.str(i, 0)] = summary.i64(i, 1);

    auto page_params = scope;
    page_params.push_back(std::to_string(page_size));
    page_params.push_back(std::to_string((page - 1) * page_size));
    auto result = db.exec(
        "SELECT o.id::text,o.vm_name,o.state,o.created_at::text,f.name,i.name,o.correlation_id::text,"
        "o.project_id::text,p.name FROM orders o "
        "JOIN flavors f ON f.id=o.flavor_id JOIN images i ON i.id=o.image_id "
        "JOIN projects p ON p.id=o.project_id" + where + " ORDER BY " + column + " " + direction +
        " LIMIT $7::int OFFSET $8::int",
        page_params);

    json items = json::array();
    for (int i = 0; i < result.row_count(); ++i) items.push_back(order_summary_row(result, i));
    callback(json_response(200, {{"items", items},
                                 {"page", page},
                                 {"pageSize", page_size},
                                 {"total", total_rows},
                                 {"summary", {{"byState", by_state}}}}));
}

} // namespace

void register_order_routes(Runtime& runtime) {
    using namespace drogon;

    app().registerHandler(
        "/api/v1/orders",
        guarded(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback) {
            list_orders(runtime, request, std::move(callback), std::nullopt);
        }),
        {Get});

    app().registerHandler(
        "/api/v1/projects/{1}/orders",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string project_id) {
            const auto id = parse_id(project_id);
            if (!id) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist",
                                        correlation_id(request)));
                return;
            }
            list_orders(runtime, request, std::move(callback), id);
        }),
        {Get});

    app().registerHandler(
        "/api/v1/projects/{1}/orders",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string project_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            const auto parsed = parse_id(project_id);
            if (!parsed) {
                callback(error_response(404, "PROJECT_NOT_FOUND", "Project does not exist", correlation));
                return;
            }

            std::string parse_error;
            const auto body = parse_body(request, parse_error);
            if (!body) {
                callback(error_response(400, "INVALID_JSON", parse_error, correlation));
                return;
            }
            for (const char* key : {"imageId", "flavorId", "vmName"})
                if (!body->contains(key)) {
                    callback(error_response(400, "VALIDATION_ERROR",
                                            std::string("Missing field: ") + key, correlation));
                    return;
                }
            std::string idempotency = request->getHeader("idempotency-key");
            if (idempotency.empty()) idempotency = body->value("idempotencyKey", "");
            if (idempotency.empty() || idempotency.size() > 128) {
                callback(error_response(400, "VALIDATION_ERROR",
                                        "Idempotency-Key header (1-128 characters) is required", correlation));
                return;
            }
            const std::string vm_name = body->value("vmName", "");
            if (vm_name.empty() || vm_name.size() > 63) {
                callback(error_response(400, "VALIDATION_ERROR", "vmName must be 1-63 characters", correlation));
                return;
            }
            const auto value_of = [&](const char* key) -> std::string {
                if (!body->contains(key)) return {};
                const auto& value = (*body)[key];
                if (value.is_number_integer()) return std::to_string(value.get<long long>());
                if (value.is_string()) return value.get<std::string>();
                return {};
            };
            const auto image_id = parse_id(value_of("imageId"));
            const auto flavor_id = parse_id(value_of("flavorId"));
            if (!image_id || !flavor_id) {
                callback(error_response(400, "VALIDATION_ERROR", "imageId and flavorId must be positive integers",
                                        correlation));
                return;
            }

            auto db = runtime.db();
            infra::Transaction transaction(db);
            const long long project = *parsed;
            std::string code, message;
            if (!ensure_project_visible(runtime, db, project, *actor, code, message)) {
                callback(error_response(404, code, message, correlation));
                return;
            }
            const auto access = project_access(db, project, *actor);
            if (!access.member || !access.writer) {
                callback(error_response(403, "FORBIDDEN", "Project role does not allow ordering VMs", correlation));
                return;
            }

            // Lock the project row so concurrent orders cannot both pass the quota check.
            auto catalog = db.exec(
                "SELECT f.vcpu,f.memory_mb,f.disk_gb FROM projects p "
                "JOIN images i ON i.id=$2::bigint AND i.active "
                "JOIN flavors f ON f.id=$3::bigint AND f.active "
                "WHERE p.id=$1::bigint AND p.status='ACTIVE' FOR UPDATE OF p",
                {std::to_string(project), std::to_string(*image_id), std::to_string(*flavor_id)});
            if (catalog.empty()) {
                callback(error_response(422, "ORDER_NOT_ALLOWED",
                                        "Image or flavor is not available for this project", correlation));
                return;
            }
            const long long vcpu = catalog.i64(0, 0);
            const long long memory = catalog.i64(0, 1);
            const long long disk = catalog.i64(0, 2);

            auto replay = db.exec(
                "SELECT id::text,state FROM orders WHERE project_id=$1::bigint AND requested_by=$2::bigint "
                "AND idempotency_key=$3",
                {std::to_string(project), actor->id, idempotency});
            if (!replay.empty()) {
                transaction.commit();
                callback(json_response(200, {{"orderId", replay.str(0, 0)},
                                             {"state", replay.str(0, 1)},
                                             {"idempotentReplay", true}}));
                return;
            }

            auto limits = db.exec("SELECT resource,limit_value FROM quotas WHERE project_id=$1::bigint FOR UPDATE",
                                  {std::to_string(project)});
            std::map<std::string, long long> limit_by_resource;
            for (int i = 0; i < limits.row_count(); ++i)
                limit_by_resource[limits.str(i, 0)] = limits.i64(i, 1);

            auto used = db.exec(kEffectiveReservations, {std::to_string(project)});
            std::map<std::string, long long> used_by_resource;
            for (int i = 0; i < used.row_count(); ++i)
                used_by_resource[used.str(i, 0)] = used.i64(i, 1);

            const std::map<std::string, long long> requested = {
                {"VCPU", vcpu}, {"MEMORY_MB", memory}, {"DISK_GB", disk}, {"INSTANCE", 1}};
            for (const auto& [resource, amount] : requested) {
                const auto limit = limit_by_resource.find(resource);
                if (limit == limit_by_resource.end() || used_by_resource[resource] + amount > limit->second) {
                    callback(error_response(422, "QUOTA_EXCEEDED",
                                            "Project quota exceeded for resource: " + resource, correlation));
                    return;
                }
            }

            auto created = db.exec(
                "INSERT INTO orders(id,project_id,requested_by,image_id,flavor_id,vm_name,state,"
                "idempotency_key,correlation_id) "
                "VALUES(gen_random_uuid(),$1::bigint,$2::bigint,$3::bigint,$4::bigint,$5,'PENDING',$6,gen_random_uuid()) "
                "RETURNING id::text,correlation_id::text",
                {std::to_string(project), actor->id, std::to_string(*image_id), std::to_string(*flavor_id),
                 vm_name, idempotency});
            const std::string order_id = created.str(0, 0);
            const std::string order_correlation = created.str(0, 1);

            db.exec(
                "INSERT INTO resource_reservations(order_id,project_id,resource,amount) "
                "VALUES($1::uuid,$2::bigint,'VCPU',$3::bigint),($1::uuid,$2::bigint,'MEMORY_MB',$4::bigint),"
                "($1::uuid,$2::bigint,'DISK_GB',$5::bigint),($1::uuid,$2::bigint,'INSTANCE',1)",
                {order_id, std::to_string(project), std::to_string(vcpu), std::to_string(memory),
                 std::to_string(disk)});
            db.exec("INSERT INTO order_events(order_id,to_state,event_type) VALUES($1::uuid,'PENDING','ORDER_CREATED')",
                    {order_id});

            auto provider = db.exec(
                "SELECT i.provider_image_id,f.name,f.vcpu,f.memory_mb,f.disk_gb FROM images i, flavors f "
                "WHERE i.id=$1::bigint AND f.id=$2::bigint",
                {std::to_string(*image_id), std::to_string(*flavor_id)});
            queue_event(db, "vm.provision.requested", order_id, order_correlation,
                        {{"orderId", order_id},
                         {"projectId", project},
                         {"providerImageId", provider.str(0, 0)},
                         {"flavor", {{"name", provider.str(0, 1)},
                                     {"vcpu", provider.i64(0, 2)},
                                     {"memoryMb", provider.i64(0, 3)},
                                     {"diskGb", provider.i64(0, 4)}}},
                         {"vmName", vm_name}});
            write_audit(db, *actor, project, "ORDER_CREATED", "ORDER", order_id, order_correlation,
                        {{"vmName", vm_name}});
            transaction.commit();

            ++runtime.orders_accepted;
            callback(json_response(202, {{"orderId", order_id},
                                         {"correlationId", order_correlation},
                                         {"state", "PENDING"},
                                         {"statusUrl", "/api/v1/orders/" + order_id}}));
        }),
        {Post});

    app().registerHandler(
        "/api/v1/orders/{1}",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT o.id::text,o.state,o.vm_name,o.created_at::text,o.updated_at::text,"
                "f.name,f.vcpu,f.memory_mb,f.disk_gb,i.name,COALESCE(vm.provider_vm_id,''),"
                "COALESCE(host(vm.private_ip),''),o.project_id::text,p.name,o.correlation_id::text,"
                "COALESCE(o.failure_code,'') "
                "FROM orders o JOIN flavors f ON f.id=o.flavor_id JOIN images i ON i.id=o.image_id "
                "JOIN projects p ON p.id=o.project_id LEFT JOIN virtual_machines vm ON vm.order_id=o.id "
                "WHERE o.id=$1::uuid AND (EXISTS (SELECT 1 FROM project_members pm "
                "  WHERE pm.project_id=o.project_id AND pm.user_id=$2::bigint) OR $3::boolean)",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            if (result.empty()) {
                callback(error_response(404, "NOT_FOUND", "Order not found", correlation));
                return;
            }
            callback(json_response(200,
                                   {{"orderId", result.str(0, 0)},
                                    {"state", result.str(0, 1)},
                                    {"vmName", result.str(0, 2)},
                                    {"createdAt", result.str(0, 3)},
                                    {"updatedAt", result.str(0, 4)},
                                    {"flavor", {{"name", result.str(0, 5)},
                                                {"vcpu", result.i64(0, 6)},
                                                {"memoryMb", result.i64(0, 7)},
                                                {"diskGb", result.i64(0, 8)}}},
                                    {"image", result.str(0, 9)},
                                    {"providerVmId", result.str(0, 10)},
                                    {"privateIp", result.str(0, 11)},
                                    {"projectId", std::stoll(result.str(0, 12))},
                                    {"projectName", result.str(0, 13)},
                                    {"correlationId", result.str(0, 14)},
                                    {"failureCode", result.str(0, 15)}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/orders/{1}/events",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            auto result = db.exec(
                "SELECT e.from_state,e.to_state,e.event_type,e.details::text,e.occurred_at::text "
                "FROM order_events e JOIN orders o ON o.id=e.order_id "
                "WHERE e.order_id=$1::uuid AND (EXISTS (SELECT 1 FROM project_members pm "
                "  WHERE pm.project_id=o.project_id AND pm.user_id=$2::bigint) OR $3::boolean) "
                "ORDER BY e.occurred_at DESC, e.id DESC",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            json items = json::array();
            for (int i = 0; i < result.row_count(); ++i) {
                json details = json::object();
                const auto raw = result.at(i, 3);
                if (raw) {
                    try {
                        details = json::parse(*raw);
                    } catch (...) {
                    }
                }
                items.push_back({{"fromState", result.str(i, 0)},
                                 {"toState", result.str(i, 1)},
                                 {"eventType", result.str(i, 2)},
                                 {"details", details},
                                 {"occurredAt", result.str(i, 4)}});
            }
            callback(json_response(200, {{"items", items}}));
        }),
        {Get});

    app().registerHandler(
        "/api/v1/orders/{1}/retry",
        guarded_path(runtime, [&runtime](const HttpRequestPtr& request,
                                    std::function<void(const HttpResponsePtr&)>&& callback,
                                    std::string order_id) {
            const std::string correlation = correlation_id(request);
            const auto actor = authenticate(runtime, request);
            if (!actor) {
                callback(error_response(401, "UNAUTHORIZED", "Sign in to continue", correlation));
                return;
            }
            auto db = runtime.db();
            infra::Transaction transaction(db);
            auto original = db.exec(
                "SELECT o.project_id::text,o.image_id::text,o.flavor_id::text,o.vm_name,"
                "f.vcpu,f.memory_mb,f.disk_gb,o.correlation_id::text "
                "FROM orders o JOIN flavors f ON f.id=o.flavor_id JOIN projects p ON p.id=o.project_id "
                "WHERE o.id=$1::uuid AND o.state='FAILED' AND (EXISTS (SELECT 1 FROM project_members pm "
                "  WHERE pm.project_id=o.project_id AND pm.user_id=$2::bigint AND pm.role_code<>'VIEWER') "
                "  OR $3::boolean) FOR UPDATE OF p",
                {order_id, actor->id, actor->staff() ? "true" : "false"});
            if (original.empty()) {
                callback(error_response(409, "RETRY_NOT_ALLOWED",
                                        "Only a failed order you can manage may be retried", correlation));
                return;
            }
            const std::string project = original.str(0, 0);
            const std::string image_id = original.str(0, 1);
            const std::string flavor_id = original.str(0, 2);
            const std::string vm_name = original.str(0, 3);
            const long long vcpu = original.i64(0, 4);
            const long long memory = original.i64(0, 5);
            const long long disk = original.i64(0, 6);

            auto limits = db.exec("SELECT resource,limit_value FROM quotas WHERE project_id=$1::bigint FOR UPDATE",
                                  {project});
            std::map<std::string, long long> limit_by_resource;
            for (int i = 0; i < limits.row_count(); ++i)
                limit_by_resource[limits.str(i, 0)] = limits.i64(i, 1);
            auto used = db.exec(kEffectiveReservations, {project});
            std::map<std::string, long long> used_by_resource;
            for (int i = 0; i < used.row_count(); ++i)
                used_by_resource[used.str(i, 0)] = used.i64(i, 1);
            const std::map<std::string, long long> requested = {
                {"VCPU", vcpu}, {"MEMORY_MB", memory}, {"DISK_GB", disk}, {"INSTANCE", 1}};
            for (const auto& [resource, amount] : requested) {
                const auto limit = limit_by_resource.find(resource);
                if (limit == limit_by_resource.end() || used_by_resource[resource] + amount > limit->second) {
                    callback(error_response(422, "QUOTA_EXCEEDED", "Project quota does not allow a retry",
                                            correlation));
                    return;
                }
            }

            auto created = db.exec(
                "INSERT INTO orders(id,project_id,requested_by,image_id,flavor_id,vm_name,state,"
                "idempotency_key,correlation_id) "
                "VALUES(gen_random_uuid(),$1::bigint,$2::bigint,$3::bigint,$4::bigint,$5,'PENDING',$6,gen_random_uuid()) "
                "RETURNING id::text,correlation_id::text",
                {project, actor->id, image_id, flavor_id, vm_name, "retry-" + security::random_uuid()});
            const std::string new_id = created.str(0, 0);
            const std::string new_correlation = created.str(0, 1);
            db.exec(
                "INSERT INTO resource_reservations(order_id,project_id,resource,amount) "
                "VALUES($1::uuid,$2::bigint,'VCPU',$3::bigint),($1::uuid,$2::bigint,'MEMORY_MB',$4::bigint),"
                "($1::uuid,$2::bigint,'DISK_GB',$5::bigint),($1::uuid,$2::bigint,'INSTANCE',1)",
                {new_id, project, std::to_string(vcpu), std::to_string(memory), std::to_string(disk)});
            db.exec(
                "INSERT INTO order_events(order_id,to_state,event_type,details) "
                "VALUES($1::uuid,'PENDING','ORDER_RETRY_CREATED',jsonb_build_object('sourceOrderId',$2::text))",
                {new_id, order_id});
            auto provider = db.exec(
                "SELECT i.provider_image_id,f.name FROM images i, flavors f WHERE i.id=$1::bigint AND f.id=$2::bigint",
                {image_id, flavor_id});
            queue_event(db, "vm.provision.requested", new_id, new_correlation,
                        {{"orderId", new_id},
                         {"projectId", std::stoll(project)},
                         {"providerImageId", provider.str(0, 0)},
                         {"flavor", {{"name", provider.str(0, 1)},
                                     {"vcpu", vcpu},
                                     {"memoryMb", memory},
                                     {"diskGb", disk}}},
                         {"vmName", vm_name},
                         {"retryOf", order_id}});
            write_audit(db, *actor, std::stoll(project), "ORDER_RETRIED", "ORDER", new_id, new_correlation,
                        {{"sourceOrderId", order_id}});
            transaction.commit();
            ++runtime.orders_accepted;
            callback(json_response(202, {{"orderId", new_id},
                                         {"state", "PENDING"},
                                         {"retryOf", order_id},
                                         {"correlationId", new_correlation}}));
        }),
        {Post});
}

} // namespace vmaas::api
