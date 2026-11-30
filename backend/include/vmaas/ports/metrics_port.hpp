#pragma once

#include <string>
#include <vector>

namespace vmaas::ports {

struct MetricSample {
    std::string metric_name;
    double value{};
    std::string unit;
    std::string observed_at; // RFC3339, empty when the source did not provide one
    std::string source;      // "prometheus" for real samples, "synthetic" for the fallback
};

struct ProbedVm {
    std::string provider_vm_id;
    std::string state;     // ACTIVE / STOPPED / ERROR / UNKNOWN
    std::string private_ip;
    std::vector<MetricSample> samples;
};

// Monitoring integration boundary. The demonstration adapter implements the
// Prometheus HTTP API; tests and offline demos can substitute a synthetic one
// without touching the metrics worker.
class MetricsProvider {
public:
    virtual ~MetricsProvider() = default;

    // Returns the metrics the monitoring backend currently holds for this VM.
    // monitoring_name is the identifier that backend labels the VM by (for
    // libvirt: the domain name), so query templates stay provider-agnostic.
    virtual std::vector<MetricSample> collect(const std::string& provider_vm_id,
                                              const std::string& monitoring_name) = 0;

    // Verifies that the monitoring backend answers.
    virtual bool healthy() = 0;

    virtual std::string describe() const = 0;
};

} // namespace vmaas::ports
