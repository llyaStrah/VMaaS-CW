#include "../common/config.hpp"
#include "../infra/db.hpp"
#include "../infra/outbox.hpp"
#include "../kafka/kafka.hpp"
#include "../providers/compute_provider.hpp"
#include "../providers/prometheus_metrics.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <thread>

namespace {
using namespace vmaas;
using json = nlohmann::json;

std::atomic<bool> running{true};
void handle_signal(int) { running = false; }

void log_info(const std::string& message) {
    std::cout << "{\"level\":\"info\",\"service\":\"metrics\",\"message\":\"" << message << "\"}" << std::endl;
}
void log_warn(const std::string& message) {
    std::cerr << "{\"level\":\"warn\",\"service\":\"metrics\",\"message\":\"" << message << "\"}" << std::endl;
}
void log_error(const std::string& message, const std::string& error) {
    std::cerr << "{\"level\":\"error\",\"service\":\"metrics\",\"message\":\"" << message
              << "\",\"error\":\"" << error << "\"}" << std::endl;
}

struct VmRow {
    long long id{};
    std::string order_id, project_id, name, state, provider_vm_id, correlation_id;
};

std::vector<VmRow> load_vms(infra::Connection& db) {
    auto result = db.exec(
        "SELECT vm.id,vm.order_id::text,vm.project_id::text,vm.name,vm.state,"
        "COALESCE(vm.provider_vm_id,''),o.correlation_id::text "
        "FROM virtual_machines vm JOIN orders o ON o.id=vm.order_id "
        "WHERE vm.state<>'DELETED' ORDER BY vm.id");
    std::vector<VmRow> vms;
    vms.reserve(static_cast<std::size_t>(result.row_count()));
    for (int i = 0; i < result.row_count(); ++i) {
        VmRow row;
        row.id = result.i64(i, 0);
        row.order_id = result.str(i, 1);
        row.project_id = result.str(i, 2);
        row.name = result.str(i, 3);
        row.state = result.str(i, 4);
        row.provider_vm_id = result.str(i, 5);
        row.correlation_id = result.str(i, 6);
        vms.push_back(std::move(row));
    }
    return vms;
}

// Domain state is derived from the provider, so the database never drifts from
// the hypervisor. A failed inspection keeps the last known good state.
void reconcile_state(infra::Connection& db, ports::ComputeProvider& compute, const config::WorkerConfig& settings,
                     const VmRow& vm, ports::MetricsProvider& metrics) {
    if (vm.provider_vm_id.empty()) return;
    std::string observed_state = vm.state;
    std::string private_ip;
    // The mock provider keeps its state in memory, so after a restart it cannot
    // confirm existing VMs. In mock mode the database stays authoritative and
    // only the real hypervisor is used to reconcile state.
    if (settings.compute_provider != "mock") {
        try {
            const auto info = compute.inspect(vm.provider_vm_id);
            private_ip = info.private_ip;
            if (info.state == "ACTIVE") observed_state = "ACTIVE";
            else if (info.state == "STOPPED") observed_state = "STOPPED";
            else if (info.state == "ERROR" || info.state == "DELETED") observed_state = "ERROR";
        } catch (const std::exception& error) {
            log_error("state inspection failed for " + vm.name, error.what());
        }
    }

    // The monitoring backend labels the VM by the provider's own identifier (the
    // libvirt domain name), not by the user-facing VM name.
    std::string monitoring_name = compute.monitoring_domain(vm.provider_vm_id);
    if (monitoring_name.empty()) monitoring_name = vm.name;

    auto samples = metrics.collect(vm.provider_vm_id, monitoring_name);
    if (samples.empty() && settings.metrics_source == "auto") {
        // Never hide the fallback: one warning per VM per cycle, and every
        // sample carries source=synthetic so stored data stays attributable.
        log_warn("Prometheus returned no metrics for " + vm.name + " (domain " + monitoring_name +
                 "), falling back to synthetic metrics");
        providers::SyntheticMetricsProvider fallback("prometheus returned no series for the VM");
        samples = fallback.collect(vm.provider_vm_id, monitoring_name);
    }

    infra::Transaction transaction(db);
    if (observed_state != vm.state) {
        db.exec("UPDATE virtual_machines SET state=$2 WHERE id=$1::bigint",
                {std::to_string(vm.id), observed_state});
        db.exec("INSERT INTO order_events(order_id,to_state,event_type,details) "
                "VALUES($1::uuid,$2,'VM_STATE_CHANGED',jsonb_build_object('observedBy','monitoring'))",
                {vm.order_id, observed_state});
        infra::outbox::queue(db, kafka::topics::kStateChanged, vm.order_id, vm.correlation_id,
                             {{"orderId", vm.order_id},
                              {"fromState", vm.state},
                              {"toState", observed_state},
                              {"source", "monitoring"}});
    }
    if (!private_ip.empty())
        db.exec("UPDATE virtual_machines SET private_ip=$2::inet WHERE id=$1::bigint AND private_ip IS NULL",
                {std::to_string(vm.id), private_ip});

    for (const auto& sample : samples) {
        db.exec(
            "INSERT INTO metric_samples(vm_id,metric_name,value,unit,observed_at,source) "
            "VALUES($1::bigint,$2,$3::double precision,$4,COALESCE($5::timestamptz,now()),$6)",
            {std::to_string(vm.id), sample.metric_name, std::to_string(sample.value), sample.unit,
             sample.observed_at.empty() ? std::nullopt : std::optional<std::string>(sample.observed_at),
             sample.source.empty() ? std::string("unknown") : sample.source});
    }
    if (!samples.empty()) {
        json values = json::array();
        for (const auto& sample : samples)
            values.push_back({{"name", sample.metric_name}, {"value", sample.value}, {"unit", sample.unit}});
        infra::outbox::queue(db, kafka::topics::kMetricsCollected, vm.order_id, vm.correlation_id,
                             {{"orderId", vm.order_id}, {"metrics", values}});
    }
    transaction.commit();
}

} // namespace

int main() {
    using namespace vmaas;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    config::WorkerConfig settings;
    try {
        settings = config::WorkerConfig::load("vmaas-metrics");
    } catch (const std::exception& error) {
        log_error("configuration error", error.what());
        return 1;
    }

    std::unique_ptr<ports::ComputeProvider> compute;
    std::unique_ptr<ports::MetricsProvider> metrics;
    std::unique_ptr<kafka::Producer> producer;
    try {
        compute = providers::make_compute_provider(settings.compute_provider);
        providers::PrometheusSettings prometheus_settings{
            settings.prometheus_url, settings.prometheus_cpu_query, settings.prometheus_memory_query,
            settings.prometheus_state_query};
        const std::string source = settings.metrics_source == "auto" && settings.compute_provider == "mock"
                                       ? "synthetic"
                                       : settings.metrics_source;
        metrics = providers::make_metrics_provider(source, prometheus_settings);
        for (int attempt = 0; attempt < 30 && !producer; ++attempt) {
            try {
                producer = std::make_unique<kafka::Producer>(settings.kafka_brokers);
            } catch (const std::exception& error) {
                log_error("waiting for Kafka", error.what());
                std::this_thread::sleep_for(std::chrono::seconds(3));
            }
        }
    } catch (const std::exception& error) {
        log_error("configuration error", error.what());
        return 1;
    }
    if (!producer) {
        log_error("giving up", "Kafka is not reachable");
        return 1;
    }

    infra::Pool pool(settings.database_url, 2);
    log_info("metrics worker started with provider " + metrics->describe());
    if (settings.metrics_source != "synthetic" && (settings.metrics_source == "prometheus" || settings.metrics_source == "auto"))
        log_info(std::string("Prometheus reachable: ") + (metrics->healthy() ? "yes" : "no"));

    while (running) {
        const auto started = std::chrono::steady_clock::now();
        try {
            auto db = pool.acquire();
            for (const auto& vm : load_vms(db)) reconcile_state(db, *compute, settings, vm, *metrics);
        } catch (const std::exception& error) {
            log_error("metrics cycle failed", error.what());
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started);
        const auto remaining = std::chrono::seconds(settings.metrics_interval_seconds) - elapsed;
        for (int second = 0; second < remaining.count() && running; ++second)
            std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    log_info("metrics worker stopped");
    return 0;
}
