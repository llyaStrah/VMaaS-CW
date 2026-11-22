#include "../common/backoff.hpp"
#include "../common/config.hpp"
#include "../infra/db.hpp"
#include "../infra/outbox.hpp"
#include "../kafka/kafka.hpp"
#include "../providers/compute_provider.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace vmaas;

std::atomic<bool> running{true};
void handle_signal(int) { running = false; }

void log_info(const std::string& message, const std::string& correlation = {}) {
    std::cout << "{\"level\":\"info\",\"service\":\"worker\",\"correlationId\":\"" << correlation
              << "\",\"message\":\"" << message << "\"}" << std::endl;
}
void log_error(const std::string& message, const std::string& error, const std::string& correlation = {}) {
    std::cerr << "{\"level\":\"error\",\"service\":\"worker\",\"correlationId\":\"" << correlation
              << "\",\"message\":\"" << message << "\",\"error\":\"" << error << "\"}" << std::endl;
}

struct OrderRow {
    std::string id, project_id, state, vm_name, provider_image_id, flavor_name, correlation_id;
    int vcpu{}, memory_mb{}, disk_gb{};
};

std::optional<OrderRow> load_order(infra::Connection& db, const std::string& order_id) {
    auto result = db.exec(
        "SELECT o.id::text,o.project_id::text,o.state,o.vm_name,i.provider_image_id,f.name,"
        "f.vcpu,f.memory_mb,f.disk_gb,o.correlation_id::text "
        "FROM orders o JOIN images i ON i.id=o.image_id JOIN flavors f ON f.id=o.flavor_id "
        "WHERE o.id=$1::uuid",
        {order_id});
    if (result.empty()) return std::nullopt;
    OrderRow order;
    order.id = result.str(0, 0);
    order.project_id = result.str(0, 1);
    order.state = result.str(0, 2);
    order.vm_name = result.str(0, 3);
    order.provider_image_id = result.str(0, 4);
    order.flavor_name = result.str(0, 5);
    order.vcpu = static_cast<int>(result.i64(0, 6));
    order.memory_mb = static_cast<int>(result.i64(0, 7));
    order.disk_gb = static_cast<int>(result.i64(0, 8));
    order.correlation_id = result.str(0, 9);
    return order;
}

bool terminal(const std::string& state) {
    return state == "READY" || state == "FAILED" || state == "DELETED" || state == "CANCELLED" ||
           state == "STOPPED" || state == "STOPPING";
}

// Consumes an event at most once. The marker is written in the same transaction
// as the business result, so a crash before commit leaves the event replayable
// and a redelivery after commit becomes a no-op instead of a second VM.
bool was_consumed(infra::Connection& db, const std::string& event_id) {
    auto result = db.exec("SELECT 1 FROM consumed_events WHERE event_id=$1::uuid", {event_id});
    return !result.empty();
}

void mark_consumed(infra::Connection& db, const std::string& event_id, const std::string& event_type) {
    db.exec("INSERT INTO consumed_events(event_id,event_type) VALUES($1::uuid,$2) ON CONFLICT DO NOTHING",
            {event_id, event_type});
}

bool transition_to_provisioning(infra::Connection& db, const OrderRow& order) {
    auto updated = db.exec(
        "UPDATE orders SET state='PROVISIONING',updated_at=now() WHERE id=$1::uuid AND state='PENDING'",
        {order.id});
    if (updated.affected_rows() != "1") return false;
    db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type) "
            "VALUES($1::uuid,'PENDING','PROVISIONING','PROVISIONING_STARTED')",
            {order.id});
    return true;
}

void finish_ready(infra::Connection& db, const OrderRow& order, const ports::VmInfo& vm,
                const std::string& event_id) {
    infra::Transaction transaction(db);
    db.exec(
        "INSERT INTO virtual_machines(order_id,project_id,provider_vm_id,name,state,private_ip) "
        "VALUES($1::uuid,$2::bigint,$3,$4,'ACTIVE',NULLIF($5,'')::inet) "
        "ON CONFLICT(order_id) DO UPDATE SET provider_vm_id=EXCLUDED.provider_vm_id,state='ACTIVE',"
        "private_ip=EXCLUDED.private_ip",
        {order.id, order.project_id, vm.provider_id, order.vm_name, vm.private_ip});
    db.exec("UPDATE orders SET state='READY',updated_at=now(),failure_code=NULL WHERE id=$1::uuid AND state='PROVISIONING'",
            {order.id});
    db.exec("UPDATE resource_reservations SET status='COMMITTED' WHERE order_id=$1::uuid AND status='HELD'",
            {order.id});
    db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type,details) "
            "VALUES($1::uuid,'PROVISIONING','READY','VM_PROVISIONED',"
            "jsonb_build_object('providerVmId',$2::text,'privateIp',$3::text))",
            {order.id, vm.provider_id, vm.private_ip});
    infra::outbox::queue(db, kafka::topics::kProvisioned, order.id, order.correlation_id,
                         {{"orderId", order.id},
                          {"providerVmId", vm.provider_id},
                          {"privateIp", vm.private_ip},
                          {"state", "READY"}});
    infra::outbox::queue(db, kafka::topics::kStateChanged, order.id, order.correlation_id,
                         {{"orderId", order.id}, {"fromState", "PROVISIONING"}, {"toState", "READY"}});
    mark_consumed(db, event_id, kafka::topics::kProvisionRequested);
    transaction.commit();
}

void finish_failed(infra::Connection& db, const OrderRow& order, const std::string& reason,
                   const std::string& event_id) {
    infra::Transaction transaction(db);
    db.exec("UPDATE orders SET state='FAILED',failure_code='PROVIDER_PROVISIONING_FAILED',updated_at=now() "
            "WHERE id=$1::uuid AND state IN ('PENDING','PROVISIONING')",
            {order.id});
    db.exec("UPDATE resource_reservations SET status='RELEASED',released_at=now() "
            "WHERE order_id=$1::uuid AND status IN ('HELD','COMMITTED')",
            {order.id});
    db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type,details) "
            "VALUES($1::uuid,$2,'FAILED','PROVISIONING_FAILED',jsonb_build_object('reason',$3::text))",
            {order.id, order.state, reason.substr(0, 2000)});
    infra::outbox::queue(db, kafka::topics::kProvisionFailed, order.id, order.correlation_id,
                         {{"orderId", order.id},
                          {"errorCode", "PROVIDER_PROVISIONING_FAILED"},
                          {"retryable", false},
                          {"reason", reason.substr(0, 500)}});
    infra::outbox::queue(db, kafka::topics::kStateChanged, order.id, order.correlation_id,
                         {{"orderId", order.id}, {"fromState", order.state}, {"toState", "FAILED"}});
    mark_consumed(db, event_id, kafka::topics::kProvisionRequested);
    transaction.commit();
}

// An order stays PENDING until its provisioning command is consumed. If that
// command was lost (a crash between commit and publication, a purged topic, a
// worker with the wrong consumer group), the order holds its quota reservation
// forever. The sweeper cancels such orders in one short transaction and queues
// the state change through the outbox, so the reservation release and the
// event become visible together. FOR UPDATE SKIP LOCKED keeps two workers from
// cancelling the same order.
int cancel_expired_orders(infra::Connection& db, int ttl_seconds) {
    infra::Transaction transaction(db);
    auto expired = db.exec(
        "UPDATE orders SET state='CANCELLED',failure_code='PENDING_TIMEOUT',updated_at=now() "
        "WHERE id IN (SELECT id FROM orders WHERE state='PENDING' "
        "AND created_at < now() - ($1::int * interval '1 second') "
        "ORDER BY created_at LIMIT 100 FOR UPDATE SKIP LOCKED) "
        "RETURNING id::text,correlation_id::text",
        {std::to_string(ttl_seconds)});
    for (int row = 0; row < expired.row_count(); ++row) {
        const std::string order_id = expired.str(row, 0);
        const std::string correlation = expired.str(row, 1);
        db.exec("UPDATE resource_reservations SET status='RELEASED',released_at=now() "
                "WHERE order_id=$1::uuid AND status='HELD'",
                {order_id});
        db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type,details) "
                "VALUES($1::uuid,'PENDING','CANCELLED','ORDER_EXPIRED',"
                "jsonb_build_object('reason','PENDING_TIMEOUT','ttlSeconds',$2::int))",
                {order_id, std::to_string(ttl_seconds)});
        infra::outbox::queue(db, kafka::topics::kStateChanged, order_id, correlation,
                             {{"orderId", order_id},
                              {"fromState", "PENDING"},
                              {"toState", "CANCELLED"},
                              {"reason", "PENDING_TIMEOUT"}});
        log_info("expired pending order cancelled: " + order_id, correlation);
    }
    transaction.commit();
    return expired.row_count();
}

void provision(infra::Connection& db, ports::ComputeProvider& provider, const kafka::Envelope& event,
               const config::WorkerConfig& settings) {
    if (event.schema_version > 1) throw std::runtime_error("unsupported schema version");
    const auto order = load_order(db, event.aggregate_id.empty() ? event.payload.value("orderId", "")
                                                                : event.aggregate_id);
    if (!order) {
        log_error("order not found, message dropped", event.aggregate_id);
        return;
    }
    if (terminal(order->state) || order->state == "PROVISIONING") {
        log_info("order already handled, skipping duplicate delivery", order->correlation_id);
        return;
    }
    {
        infra::Transaction transaction(db);
        if (!transition_to_provisioning(db, *order)) {
            log_info("order state changed concurrently, skipping", order->correlation_id);
            return;
        }
        transaction.commit();
    }

    const ports::CreateVmRequest request{order->id,          order->vm_name, order->provider_image_id,
                                         order->flavor_name, order->vcpu,      order->memory_mb,
                                         order->disk_gb};
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(settings.provisioning_timeout_seconds);
    std::string last_error = "provisioning deadline exceeded";
    for (int attempt = 0; attempt < settings.max_attempts && std::chrono::steady_clock::now() < deadline;
         ++attempt) {
        try {
            ports::VmInfo vm = provider.create(request);
            while (vm.state != "ACTIVE") {
                if (vm.state == "ERROR" || vm.state == "DELETED")
                    throw std::runtime_error("provider returned terminal state " + vm.state);
                if (std::chrono::steady_clock::now() >= deadline)
                    throw std::runtime_error("timed out waiting for the VM to become ACTIVE");
                std::this_thread::sleep_for(std::chrono::seconds(2));
                vm = provider.inspect(vm.provider_id);
            }
            finish_ready(db, *order, vm, event.event_id);
            log_info("VM provisioned as " + vm.provider_id, order->correlation_id);
            return;
        } catch (const std::exception& error) {
            last_error = error.what();
            log_error("provisioning attempt failed", last_error, order->correlation_id);
            if (attempt + 1 < settings.max_attempts)
                std::this_thread::sleep_for(common::backoff_delay(std::chrono::milliseconds(500), attempt));
        }
    }
    finish_failed(db, *order, last_error, event.event_id);
    log_info("order marked FAILED", order->correlation_id);
}

void lifecycle(infra::Connection& db, ports::ComputeProvider& provider, const kafka::Envelope& event,
               const config::WorkerConfig& settings) {
    const std::string order_id = event.aggregate_id.empty() ? event.payload.value("orderId", "")
                                                            : event.aggregate_id;
    const std::string action = event.payload.value("action", "");
    auto current = db.exec(
        "SELECT o.state,vm.provider_vm_id,o.correlation_id::text FROM orders o "
        "JOIN virtual_machines vm ON vm.order_id=o.id WHERE o.id=$1::uuid",
        {order_id});
    if (current.empty()) {
        log_info("lifecycle event for a VM without provider id, skipped", order_id);
        return;
    }
    const std::string state = current.str(0, 0);
    const std::string provider_id = current.str(0, 1);
    const std::string correlation = current.str(0, 2);
    const bool applicable = (action == "START" && state == "STARTING") ||
                            (action == "STOP" && state == "STOPPING") ||
                            (action == "DELETE" && state == "DELETING") ||
                            (action == "REBOOT" && state == "READY");
    if (!applicable) {
        log_info("lifecycle action no longer applicable, skipped", correlation);
        return;
    }

    try {
        if (action == "START") provider.start(provider_id);
        else if (action == "STOP") provider.stop(provider_id);
        else if (action == "REBOOT") provider.reboot(provider_id);
        else if (action == "DELETE") provider.remove(provider_id);
    } catch (const std::exception& error) {
        db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type,details) "
                "VALUES($1::uuid,$2,$2,$3,jsonb_build_object('reason',$4::text))",
                {order_id, state, action + "_FAILED", error.what()});
        infra::outbox::queue(db, kafka::topics::kStateChanged, order_id, correlation,
                             {{"orderId", order_id}, {"fromState", state}, {"toState", state},
                              {"error", error.what()}, {"action", action}});
        log_error("lifecycle action failed", error.what(), correlation);
        return;
    }

    if (action == "STOP" || action == "START") {
        const std::string expected = action == "STOP" ? "STOPPED" : "ACTIVE";
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(settings.provisioning_timeout_seconds);
        bool reached = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto vm = provider.inspect(provider_id);
            if (vm.state == expected) {
                reached = true;
                break;
            }
            if (vm.state == "ERROR" || vm.state == "DELETED") break;
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        if (!reached) log_error("VM did not reach the expected state in time", expected, correlation);
    }

    const std::string next = action == "START" || action == "REBOOT" ? "READY"
                             : action == "STOP"                          ? "STOPPED"
                                                                          : "DELETED";
    infra::Transaction transaction(db);
    db.exec("UPDATE orders SET state=$2,updated_at=now(),failure_code=NULL WHERE id=$1::uuid",
            {order_id, next});
    db.exec("UPDATE virtual_machines SET state=CASE $2::text WHEN 'READY' THEN 'ACTIVE' "
            "WHEN 'STOPPED' THEN 'STOPPED' WHEN 'DELETED' THEN 'DELETED' ELSE state END, "
            "deleted_at=CASE WHEN $2='DELETED' THEN now() ELSE deleted_at END WHERE order_id=$1::uuid",
            {order_id, next});
    db.exec("INSERT INTO order_events(order_id,from_state,to_state,event_type) "
            "VALUES($1::uuid,$2::text,$3::text,$4)",
            {order_id, state, next, action + "_COMPLETED"});
    if (next == "DELETED")
        db.exec("UPDATE resource_reservations SET status='RELEASED',released_at=now() "
                "WHERE order_id=$1::uuid AND status='COMMITTED'",
                {order_id});
    infra::outbox::queue(db, kafka::topics::kStateChanged, order_id, correlation,
                         {{"orderId", order_id}, {"fromState", state}, {"toState", next},
                          {"action", action}});
    mark_consumed(db, event.event_id, kafka::topics::kLifecycleRequested);
    transaction.commit();
    log_info("lifecycle action completed: " + action + " -> " + next, correlation);
}

} // namespace

int main() {
    using namespace vmaas;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    config::WorkerConfig settings;
    try {
        settings = config::WorkerConfig::load("vmaas-provisioning");
    } catch (const std::exception& error) {
        log_error("configuration error", error.what());
        return 1;
    }

    std::unique_ptr<ports::ComputeProvider> provider;
    try {
        provider = providers::make_compute_provider(settings.compute_provider);
    } catch (const std::exception& error) {
        log_error("compute provider configuration error", error.what());
        return 1;
    }

    infra::Pool pool(settings.database_url, 2);
    std::unique_ptr<kafka::Producer> dlq;
    std::unique_ptr<kafka::Consumer> consumer;
    const std::vector<std::string> subscribed_topics{kafka::topics::kProvisionRequested,
                                                     kafka::topics::kLifecycleRequested};
    for (int attempt = 0; attempt < 30 && !consumer; ++attempt) {
        try {
            dlq = std::make_unique<kafka::Producer>(settings.kafka_brokers);
            consumer = std::make_unique<kafka::Consumer>(
                settings.kafka_brokers, settings.consumer_group, subscribed_topics, settings.max_attempts);
        } catch (const std::exception& error) {
            log_error("waiting for Kafka", error.what());
            dlq.reset();
            std::this_thread::sleep_for(std::chrono::seconds(3));
        }
    }
    if (!consumer) {
        log_error("giving up", "Kafka is not reachable");
        return 1;
    }

    log_info("provisioning worker started with provider " + settings.compute_provider);
    int attempts = 0;
    auto next_expiry_sweep = std::chrono::steady_clock::now();
    const int sweep_interval =
        settings.pending_sweep_interval_seconds > 0 ? settings.pending_sweep_interval_seconds : 30;
    while (running) {
        const auto message = consumer->poll(1000);
        if (settings.pending_order_ttl_seconds > 0 && std::chrono::steady_clock::now() >= next_expiry_sweep) {
            try {
                auto db = pool.acquire();
                const int cancelled = cancel_expired_orders(db, settings.pending_order_ttl_seconds);
                if (cancelled > 0)
                    log_info("cancelled " + std::to_string(cancelled) + " expired pending orders");
            } catch (const std::exception& error) {
                log_error("expired pending order sweep failed", error.what());
            }
            next_expiry_sweep = std::chrono::steady_clock::now() + std::chrono::seconds(sweep_interval);
        }
        if (!message) continue;

        std::string parse_error;
        const auto event = kafka::parse_envelope(message->payload, parse_error);
        if (!event) {
            log_error("invalid message routed to the dead-letter topic", parse_error);
            kafka::publish_to_dlq(*dlq, *message, parse_error, 1);
            dlq->flush(std::chrono::seconds(5));
            consumer->commit();
            continue;
        }

        bool handled = false;
        std::string failure;
        try {
            auto db = pool.acquire();
            if (was_consumed(db, event->event_id)) {
                log_info("duplicate event ignored: " + event->event_id, event->correlation_id);
                handled = true;
            } else if (event->event_type == kafka::topics::kProvisionRequested) {
                provision(db, *provider, *event, settings);
                handled = true;
            } else if (event->event_type == kafka::topics::kLifecycleRequested) {
                lifecycle(db, *provider, *event, settings);
                handled = true;
            } else {
                failure = "unsupported event type " + event->event_type;
            }
        } catch (const std::exception& error) {
            failure = error.what();
            log_error("event processing failed", failure, event->correlation_id);
        }

        if (handled) {
            attempts = 0;
            consumer->commit();
            continue;
        }
        ++attempts;
        if (attempts >= settings.max_attempts) {
            // The dedup row was written in a rolled-back transaction, so the
            // event can be replayed from the dead-letter topic later.
            log_error("retry limit reached, routing to the dead-letter topic", failure, event->correlation_id);
            kafka::publish_to_dlq(*dlq, *message, failure, attempts);
            dlq->flush(std::chrono::seconds(5));
            consumer->commit();
            attempts = 0;
        } else {
            std::this_thread::sleep_for(common::backoff_delay(std::chrono::milliseconds(1000), attempts - 1));
        }
    }

    log_info("provisioning worker stopped");
    return 0;
}
