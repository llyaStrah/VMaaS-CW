#pragma once

#include <memory>
#include <string>

#include "vmaas/ports/metrics_port.hpp"

namespace vmaas::providers {

struct PrometheusSettings {
    std::string base_url;
    std::string cpu_query;
    std::string memory_query;
    std::string state_query;
    int timeout_seconds{5};
    int retries{2};
};

class PrometheusMetricsProvider final : public ports::MetricsProvider {
public:
    explicit PrometheusMetricsProvider(PrometheusSettings settings);

    std::vector<ports::MetricSample> collect(const std::string& provider_vm_id,
                                             const std::string& monitoring_name) override;
    bool healthy() override;
    std::string describe() const override { return "prometheus:" + settings_.base_url; }

private:
    double query_scalar(const std::string& promql) const;
    PrometheusSettings settings_;
};

class SyntheticMetricsProvider final : public ports::MetricsProvider {
public:
    explicit SyntheticMetricsProvider(std::string reason);

    std::vector<ports::MetricSample> collect(const std::string& provider_vm_id,
                                             const std::string& monitoring_name) override;
    bool healthy() override { return true; }
    std::string describe() const override { return "synthetic:" + reason_; }

private:
    std::string reason_;
};

std::unique_ptr<ports::MetricsProvider> make_metrics_provider(const std::string& source,
                                                             const PrometheusSettings& settings);

}
