#pragma once

#include <memory>
#include <string>

#include "vmaas/ports/service_ports.hpp"

namespace vmaas::providers {

std::unique_ptr<ports::ComputeProvider> make_compute_provider(const std::string& provider_name);

}
