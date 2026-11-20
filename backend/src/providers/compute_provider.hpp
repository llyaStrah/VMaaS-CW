#pragma once

#include <memory>
#include <string>

#include "vmaas/ports/service_ports.hpp"

namespace vmaas::providers {

// "mock"    - in-memory simulation, used on Windows workstations and in CI
// "libvirt" - real QEMU/KVM domains through the libvirt C API
std::unique_ptr<ports::ComputeProvider> make_compute_provider(const std::string& provider_name);

} // namespace vmaas::providers
