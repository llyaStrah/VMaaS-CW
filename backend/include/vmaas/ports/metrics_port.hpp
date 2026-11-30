#pragma once

#include <string>
#include <vector>

namespace vmaas::ports {

struct MetricSample {
    std::string metric_name;
    double value{};
    std::string unit;
    std::string observed_at; 
    std::string source;      
};

struct ProbedVm {
    std::string provider_vm_id;
    std::string state;     
    std::string private_ip;
    std::vector<MetricSample> samples;
};


class MetricsProvider {
public:
    virtual ~MetricsProvider() = default;


    virtual std::vector<MetricSample> collect(const std::string& provider_vm_id,
                                              const std::string& monitoring_name) = 0;

    virtual bool healthy() = 0;

    virtual std::string describe() const = 0;
};

}
