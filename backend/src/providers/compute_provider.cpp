#include "compute_provider.hpp"

#include "vmaas/ports/service_ports.hpp"

#include <libvirt/libvirt.h>
#include <libvirt/virterror.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>
#include <map>
#include <mutex>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace vmaas::providers {
namespace {
std::string env(const char* key, const char* fallback = "") {
    const char* value = std::getenv(key);
    return value ? value : fallback;
}

std::string xml_escape(const std::string& input) {
    std::string result;
    for (const char c : input) {
        switch (c) {
            case '&': result += "&amp;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            case '\"': result += "&quot;"; break;
            case '\'': result += "&apos;"; break;
            default: result += c;
        }
    }
    return result;
}

std::string libvirt_error(const std::string& operation) {
    const virErrorPtr error = virGetLastError();
    return operation + (error && error->message ? ": " + std::string(error->message) : " failed");
}

void run_qemu_img(const std::string& base, const std::string& overlay, int disk_gb) {
    const pid_t child = fork();
    if (child < 0) throw std::runtime_error("Could not start qemu-img: " + std::string(std::strerror(errno)));
    if (child == 0) {
        const std::string size = std::to_string(disk_gb) + "G";
        execlp("qemu-img", "qemu-img", "create", "-f", "qcow2", "-F", "qcow2", "-b",
               base.c_str(), overlay.c_str(), size.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        throw std::runtime_error("Could not wait for qemu-img: " + std::string(std::strerror(errno)));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("qemu-img failed to create a qcow2 overlay from the local image");
}

class MockProvider final : public ports::ComputeProvider {
public:
    ports::VmInfo create(const ports::CreateVmRequest& request) override { std::lock_guard<std::mutex> lock(mutex_); states_[request.order_id] = "ACTIVE"; return {request.order_id, "ACTIVE", ""}; }
    ports::VmInfo inspect(const std::string& id) override { std::lock_guard<std::mutex> lock(mutex_); return {id, states_.contains(id) ? states_[id] : "ERROR", ""}; }
    void start(const std::string& id) override { std::lock_guard<std::mutex> lock(mutex_); states_[id] = "ACTIVE"; }
    void stop(const std::string& id) override { std::lock_guard<std::mutex> lock(mutex_); states_[id] = "STOPPED"; }
    void reboot(const std::string& id) override { std::lock_guard<std::mutex> lock(mutex_); states_[id] = "ACTIVE"; }
    void remove(const std::string& id) override { std::lock_guard<std::mutex> lock(mutex_); states_[id] = "DELETED"; }
private:
    std::map<std::string, std::string> states_;
    std::mutex mutex_;
};

class LibvirtProvider final : public ports::ComputeProvider {
public:
    LibvirtProvider()
        : uri_(env("LIBVIRT_URI", "qemu:///system")),
          image_dir_(env("LIBVIRT_IMAGE_DIR", "/var/lib/libvirt/images/base")),
          disk_dir_(env("LIBVIRT_DISK_DIR", "/var/lib/libvirt/images/vmaas")),
          network_(env("LIBVIRT_NETWORK", "default")) {
        if (image_dir_.empty() || disk_dir_.empty() || network_.empty())
            throw std::runtime_error("LIBVIRT_IMAGE_DIR, LIBVIRT_DISK_DIR and LIBVIRT_NETWORK must be configured");
        connection_ = virConnectOpen(uri_.c_str());
        if (!connection_) throw std::runtime_error(libvirt_error("Could not connect to libvirt at " + uri_));
        std::filesystem::create_directories(disk_dir_);
    }

    ~LibvirtProvider() override {
        if (connection_) virConnectClose(connection_);
    }

    ports::VmInfo create(const ports::CreateVmRequest& request) override {
        if (auto* existing = lookup(request.order_id, false)) {
            int state = VIR_DOMAIN_NOSTATE, reason = 0;
            if (virDomainGetState(existing, &state, &reason, 0) == 0 && state == VIR_DOMAIN_SHUTOFF && virDomainCreate(existing) < 0) {
                const auto error = libvirt_error("Could not resume VM creation after a previous attempt");
                virDomainFree(existing);
                throw std::runtime_error(error);
            }
            auto info = domain_info(existing, request.order_id);
            virDomainFree(existing);
            return info;
        }
        if (request.vcpu <= 0 || request.memory_mb <= 0 || request.disk_gb <= 0)
            throw std::runtime_error("VM flavor has invalid CPU, memory or disk parameters");
        std::filesystem::path image_name(request.image_provider_id);
        if (image_name.extension().empty()) image_name += ".qcow2";
        if (image_name.empty() || image_name.has_parent_path() || image_name.filename() != image_name ||
            image_name.extension() != ".qcow2")
            throw std::runtime_error("Local image reference must be a qcow2 filename within LIBVIRT_IMAGE_DIR");
        const auto base = std::filesystem::canonical(std::filesystem::path(image_dir_) / image_name);
        const auto allowed_root = std::filesystem::canonical(image_dir_);
        if (base.parent_path() != allowed_root)
            throw std::runtime_error("Local image path escapes LIBVIRT_IMAGE_DIR");

        const auto overlay = (std::filesystem::path(disk_dir_) / (request.order_id + ".qcow2")).string();
        if (!std::filesystem::exists(overlay)) run_qemu_img(base.string(), overlay, request.disk_gb);
        const std::string domain_name = "vmaas-" + request.order_id;
        std::ostringstream xml;
        xml << "<domain type='kvm'><name>" << xml_escape(domain_name) << "</name><uuid>"
            << xml_escape(request.order_id) << "</uuid><memory unit='MiB'>" << request.memory_mb
            << "</memory><currentMemory unit='MiB'>" << request.memory_mb << "</currentMemory><vcpu>"
            << request.vcpu << "</vcpu><os><type arch='x86_64' machine='q35'>hvm</type><boot dev='hd'/></os>"
            << "<features><acpi/><apic/></features><clock offset='utc'/><on_poweroff>destroy</on_poweroff>"
            << "<on_reboot>restart</on_reboot><on_crash>destroy</on_crash><devices><emulator>/usr/bin/qemu-system-x86_64</emulator>"
            << "<disk type='file' device='disk'><driver name='qemu' type='qcow2'/><source file='"
            << xml_escape(overlay) << "'/><target dev='vda' bus='virtio'/></disk><interface type='network'>"
            << "<source network='" << xml_escape(network_) << "'/><model type='virtio'/></interface>"
            << "<console type='pty'><target type='serial' port='0'/></console></devices></domain>";
        virDomainPtr domain = virDomainDefineXML(connection_, xml.str().c_str());
        if (!domain) throw std::runtime_error(libvirt_error("Could not define the VM domain"));
        if (virDomainCreate(domain) < 0) {
            const auto error = libvirt_error("Could not start the VM domain");
            virDomainFree(domain);
            throw std::runtime_error(error);
        }
        auto info = domain_info(domain, request.order_id);
        virDomainFree(domain);
        return info;
    }

    ports::VmInfo inspect(const std::string& id) override {
        auto* domain = lookup(id, true);
        auto info = domain_info(domain, id);
        virDomainFree(domain);
        return info;
    }

    void start(const std::string& id) override {
        auto* domain = lookup(id, true);
        const int result = virDomainCreate(domain);
        virDomainFree(domain);
        if (result < 0) throw std::runtime_error(libvirt_error("Could not start VM"));
    }

    void stop(const std::string& id) override {
        auto* domain = lookup(id, true);
        const int result = virDomainShutdown(domain);
        virDomainFree(domain);
        if (result < 0) throw std::runtime_error(libvirt_error("Could not request guest shutdown"));
    }

    void reboot(const std::string& id) override {
        auto* domain = lookup(id, true);
        const int result = virDomainReboot(domain, 0);
        virDomainFree(domain);
        if (result < 0) throw std::runtime_error(libvirt_error("Could not reboot VM"));
    }

    void remove(const std::string& id) override {
        auto* domain = lookup(id, false);
        if (domain) {
            int state = VIR_DOMAIN_NOSTATE, reason = 0;
            if (virDomainGetState(domain, &state, &reason, 0) < 0) {
                virDomainFree(domain);
                throw std::runtime_error(libvirt_error("Could not inspect VM before removal"));
            }
            if (state != VIR_DOMAIN_SHUTOFF && state != VIR_DOMAIN_CRASHED && virDomainDestroy(domain) < 0) {
                virDomainFree(domain);
                throw std::runtime_error(libvirt_error("Could not stop VM before removal"));
            }
            const int result = virDomainUndefineFlags(domain, VIR_DOMAIN_UNDEFINE_MANAGED_SAVE | VIR_DOMAIN_UNDEFINE_SNAPSHOTS_METADATA);
            virDomainFree(domain);
            if (result < 0) throw std::runtime_error(libvirt_error("Could not undefine VM"));
        }
        std::error_code error;
        std::filesystem::remove(std::filesystem::path(disk_dir_) / (id + ".qcow2"), error);
        if (error) throw std::runtime_error("Could not remove VM overlay disk: " + error.message());
    }

private:
    std::string uri_, image_dir_, disk_dir_, network_;
    virConnectPtr connection_{};

    virDomainPtr lookup(const std::string& id, bool required) const {
        constexpr std::array<std::size_t, 4> separators{8, 13, 18, 23};
        bool valid_uuid = id.size() == 36;
        for (std::size_t i = 0; valid_uuid && i < id.size(); ++i) {
            const bool separator = std::find(separators.begin(), separators.end(), i) != separators.end();
            valid_uuid = separator ? id[i] == '-' : std::isxdigit(static_cast<unsigned char>(id[i])) != 0;
        }
        if (!valid_uuid) throw std::runtime_error("VM provider ID is not a valid UUID");
        virDomainPtr domain = virDomainLookupByUUIDString(connection_, id.c_str());
        if (!domain && required) throw std::runtime_error(libvirt_error("Could not find VM " + id));
        return domain;
    }

    ports::VmInfo domain_info(virDomainPtr domain, const std::string& id) const {
        int state = VIR_DOMAIN_NOSTATE, reason = 0;
        if (virDomainGetState(domain, &state, &reason, 0) < 0)
            throw std::runtime_error(libvirt_error("Could not read VM state"));
        std::string mapped = "BUILD";
        if (state == VIR_DOMAIN_RUNNING || state == VIR_DOMAIN_BLOCKED) mapped = "ACTIVE";
        else if (state == VIR_DOMAIN_SHUTOFF) mapped = (reason == VIR_DOMAIN_SHUTOFF_CRASHED || reason == VIR_DOMAIN_SHUTOFF_FAILED) ? "ERROR" : "STOPPED";
        else if (state == VIR_DOMAIN_CRASHED) mapped = "ERROR";
        else if (state == VIR_DOMAIN_PAUSED || state == VIR_DOMAIN_PMSUSPENDED) mapped = "STOPPED";

        std::string ip;
        virDomainInterfacePtr* interfaces = nullptr;
        const int count = virDomainInterfaceAddresses(domain, &interfaces, VIR_DOMAIN_INTERFACE_ADDRESSES_SRC_LEASE, 0);
        if (count > 0) {
            for (int i = 0; i < count && ip.empty(); ++i)
                for (unsigned int j = 0; j < interfaces[i]->naddrs; ++j)
                    if (interfaces[i]->addrs[j].type == VIR_IP_ADDR_TYPE_IPV4) { ip = interfaces[i]->addrs[j].addr; break; }
            for (int i = 0; i < count; ++i) virDomainInterfaceFree(interfaces[i]);
            std::free(interfaces);
        }
        return {id, mapped, ip};
    }
};
} // namespace

std::unique_ptr<ports::ComputeProvider> make_compute_provider(const std::string& provider_name) {
    if (provider_name == "mock") return std::make_unique<MockProvider>();
    if (provider_name == "libvirt") return std::make_unique<LibvirtProvider>();
    throw std::runtime_error("COMPUTE_PROVIDER must be either 'mock' or 'libvirt'");
}
} // namespace vmaas::providers
