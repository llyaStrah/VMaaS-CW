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
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <map>
#include <mutex>
#include <vector>
#include <sys/stat.h>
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

// Autostart mirrors the VM's desired state ("run again after a hypervisor
// reboot"), so it is enabled on create/start and cleared on stop. It is
// best-effort on purpose: a VM that cannot be marked autostart is still usable,
// and failing provisioning over it would leave a defined domain behind.
void set_autostart(virDomainPtr domain, const std::string& id, int enabled) {
    if (virDomainSetAutostart(domain, enabled) == 0) return;
    std::cerr << "{\"level\":\"warn\",\"service\":\"compute-provider\",\"vmId\":\"" << id
              << "\",\"message\":\"could not " << (enabled ? "enable" : "disable")
              << " VM autostart\",\"error\":\"" << libvirt_error("virDomainSetAutostart") << "\"}"
              << std::endl;
}

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not read " + path.string());
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

void write_text_file(const std::filesystem::path& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write " + path.string());
    output << content;
    output.close();
    if (!output) throw std::runtime_error("Could not write " + path.string());
}

std::string yaml_escape(const std::string& input) {
    std::string result;
    for (const char c : input) {
        if (c == '"' || c == '\\') result += '\\';
        result += c;
    }
    return result;
}

// The libvirt domain name is what hypervisor-level monitoring labels the VM by.
std::string domain_name_for(const std::string& provider_vm_id) { return "vmaas-" + provider_vm_id; }

std::string sanitize_hostname(const std::string& input) {
    std::string result;
    for (const char c : input) {
        const auto value = static_cast<unsigned char>(c);
        if (std::isalnum(value) || c == '-') result += static_cast<char>(std::tolower(value));
        else if (!result.empty() && result.back() != '-') result += '-';
    }
    while (!result.empty() && result.back() == '-') result.pop_back();
    if (result.empty()) return "vmaas-vm";
    if (result.size() > 63) result.resize(63);
    return result;
}

// Runs a command without a shell, capturing stdout and stderr for error messages.
void run_process(const std::vector<std::string>& args, const std::filesystem::path& cwd,
                 const std::string& what) {
    if (args.empty()) throw std::runtime_error(what + ": no command given");
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0)
        throw std::runtime_error("Could not create a pipe for " + what + ": " + std::strerror(errno));
    const pid_t child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        throw std::runtime_error("Could not start " + what + ": " + std::strerror(errno));
    }
    if (child == 0) {
        close(pipe_fds[0]);
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0 || dup2(pipe_fds[1], STDERR_FILENO) < 0) _exit(126);
        close(pipe_fds[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(126);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(pipe_fds[1]);
    std::string output;
    std::array<char, 4096> buffer{};
    ssize_t bytes = 0;
    while ((bytes = read(pipe_fds[0], buffer.data(), buffer.size())) > 0)
        output.append(buffer.data(), static_cast<std::size_t>(bytes));
    close(pipe_fds[0]);
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        throw std::runtime_error("Could not wait for " + what + ": " + std::strerror(errno));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        const auto detail = trim(output);
        throw std::runtime_error(what + " failed" + (detail.empty() ? "" : ": " + detail));
    }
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
          network_(env("LIBVIRT_NETWORK", "default")),
          cloud_init_user_(env("LIBVIRT_CLOUD_INIT_USER", "ubuntu")) {
        if (image_dir_.empty() || disk_dir_.empty() || network_.empty())
            throw std::runtime_error("LIBVIRT_IMAGE_DIR, LIBVIRT_DISK_DIR and LIBVIRT_NETWORK must be configured");
        connection_ = virConnectOpen(uri_.c_str());
        if (!connection_) throw std::runtime_error(libvirt_error("Could not connect to libvirt at " + uri_));
        std::filesystem::create_directories(disk_dir_);
        ssh_public_key_ = resolve_ssh_public_key();
    }

    ~LibvirtProvider() override {
        if (connection_) virConnectClose(connection_);
    }

    ports::VmInfo create(const ports::CreateVmRequest& request) override {
        if (auto* existing = lookup(request.order_id, false)) {
            int state = VIR_DOMAIN_NOSTATE, reason = 0;
            // Active VMs are expected to come back after a hypervisor reboot.
            set_autostart(existing, request.order_id, 1);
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
        const std::string domain_name = domain_name_for(request.order_id);
        // NoCloud seed ISO (volume label "cidata"): sets the hostname and installs
        // the SSH key, so the guest gets a DHCP address and can be reached by ssh.
        const auto seed_iso = write_seed_iso(request.order_id, request.name);
        std::ostringstream xml;
        xml << "<domain type='kvm'><name>" << xml_escape(domain_name) << "</name><uuid>"
            << xml_escape(request.order_id) << "</uuid><memory unit='MiB'>" << request.memory_mb
            << "</memory><currentMemory unit='MiB'>" << request.memory_mb << "</currentMemory><vcpu>"
            << request.vcpu << "</vcpu><os><type arch='x86_64' machine='q35'>hvm</type><boot dev='hd'/></os>"
            << "<features><acpi/><apic/></features><clock offset='utc'/><on_poweroff>destroy</on_poweroff>"
            << "<on_reboot>restart</on_reboot><on_crash>destroy</on_crash><devices><emulator>/usr/bin/qemu-system-x86_64</emulator>"
            << "<controller type='sata' index='0'/>"
            << "<disk type='file' device='disk'><driver name='qemu' type='qcow2'/><source file='"
            << xml_escape(overlay) << "'/><target dev='vda' bus='virtio'/></disk>"
            << "<disk type='file' device='cdrom'><driver name='qemu' type='raw'/><source file='"
            << xml_escape(seed_iso) << "'/><target dev='sda' bus='sata'/><readonly/></disk><interface type='network'>"
            << "<source network='" << xml_escape(network_) << "'/><model type='virtio'/></interface>"
            << "<console type='pty'><target type='serial' port='0'/></console></devices></domain>";
        virDomainPtr domain = virDomainDefineXML(connection_, xml.str().c_str());
        if (!domain) throw std::runtime_error(libvirt_error("Could not define the VM domain"));
        // Autostart so the guest is running again after a hypervisor reboot.
        set_autostart(domain, request.order_id, 1);
        if (virDomainCreate(domain) < 0) {
            const auto error = libvirt_error("Could not start the VM domain");
            virDomainFree(domain);
            throw std::runtime_error(error);
        }
        auto info = domain_info(domain, request.order_id);
        virDomainFree(domain);
        return info;
    }

    std::string monitoring_domain(const std::string& provider_id) const override {
        return domain_name_for(provider_id);
    }

    ports::VmInfo inspect(const std::string& id) override {
        auto* domain = lookup(id, true);
        auto info = domain_info(domain, id);
        virDomainFree(domain);
        return info;
    }

    void start(const std::string& id) override {
        auto* domain = lookup(id, true);
        set_autostart(domain, id, 1);
        const int result = virDomainCreate(domain);
        virDomainFree(domain);
        if (result < 0) throw std::runtime_error(libvirt_error("Could not start VM"));
    }

    void stop(const std::string& id) override {
        auto* domain = lookup(id, true);
        // An explicitly stopped VM must stay stopped across a hypervisor reboot.
        set_autostart(domain, id, 0);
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
        std::filesystem::remove(std::filesystem::path(disk_dir_) / (id + "-seed.iso"), error);
        if (error) throw std::runtime_error("Could not remove VM cloud-init seed: " + error.message());
    }

private:
    std::string uri_, image_dir_, disk_dir_, network_, cloud_init_user_, ssh_public_key_;
    virConnectPtr connection_{};

    // Uses LIBVIRT_SSH_PUBLIC_KEY / LIBVIRT_SSH_PUBLIC_KEY_FILE when configured;
    // otherwise creates (once) an ed25519 key pair next to the VM disks, so the
    // private key stays on the hypervisor's data directory.
    std::string resolve_ssh_public_key() const {
        const std::string inline_key = trim(env("LIBVIRT_SSH_PUBLIC_KEY"));
        if (!inline_key.empty()) return inline_key;
        const std::string key_file = trim(env("LIBVIRT_SSH_PUBLIC_KEY_FILE"));
        if (!key_file.empty()) {
            const auto key = trim(read_text_file(key_file));
            if (key.empty()) throw std::runtime_error("LIBVIRT_SSH_PUBLIC_KEY_FILE is empty: " + key_file);
            return key;
        }
        const auto private_key = std::filesystem::path(disk_dir_) / "cloud-init-key";
        const auto public_key = std::filesystem::path(private_key.string() + ".pub");
        if (!std::filesystem::exists(public_key)) {
            std::filesystem::remove(private_key);
            run_process({"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "vmaas-cloud-init", "-f",
                         private_key.string()},
                        {}, "ssh-keygen (cloud-init key pair)");
        }
        std::filesystem::permissions(private_key,
                                     std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        // The worker runs as root; hand the private key to the owner of the disk
        // directory so the hypervisor's user can `ssh -i` without sudo.
        struct stat owner {};
        if (::stat(disk_dir_.c_str(), &owner) == 0) ::chown(private_key.c_str(), owner.st_uid, owner.st_gid);
        const auto key = trim(read_text_file(public_key));
        if (key.empty()) throw std::runtime_error("cloud-init public key is empty: " + public_key.string());
        return key;
    }

    std::string write_seed_iso(const std::string& order_id, const std::string& vm_name) const {
        const auto work = std::filesystem::path(disk_dir_) / "cloud-init" / order_id;
        std::filesystem::remove_all(work);
        std::filesystem::create_directories(work);
        const std::string hostname = sanitize_hostname(vm_name.empty() ? "vmaas-" + order_id : vm_name);
        std::ostringstream user_data;
        user_data << "#cloud-config\n"
                  << "hostname: " << hostname << "\n"
                  << "manage_etc_hosts: true\n"
                  << "disable_root: true\n"
                  << "ssh_pwauth: false\n"
                  << "package_update: false\n"
                  << "users:\n"
                  << "  - name: " << cloud_init_user_ << "\n"
                  << "    groups: [adm, sudo]\n"
                  << "    sudo: ALL=(ALL) NOPASSWD:ALL\n"
                  << "    shell: /bin/bash\n"
                  << "    lock_passwd: true\n"
                  << "    ssh_authorized_keys:\n"
                  << "      - \"" << yaml_escape(ssh_public_key_) << "\"\n";
        write_text_file(work / "user-data", user_data.str());
        std::ostringstream meta_data;
        meta_data << "instance-id: vmaas-" << order_id << "\n"
                  << "local-hostname: " << hostname << "\n";
        write_text_file(work / "meta-data", meta_data.str());
        const auto iso = std::filesystem::absolute(std::filesystem::path(disk_dir_) / (order_id + "-seed.iso")).string();
        run_process({"genisoimage", "-quiet", "-output", iso, "-volid", "cidata", "-joliet", "-rock",
                     "-input-charset", "utf-8", "user-data", "meta-data"},
                    work, "genisoimage (cloud-init seed ISO)");
        std::filesystem::remove_all(work);
        return iso;
    }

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

        // Prefer the DHCP lease from the libvirt network; fall back to the host
        // ARP table when the guest uses a static address.
        const auto read_ipv4 = [domain]() {
            std::string ip;
            virDomainInterfacePtr* interfaces = nullptr;
            auto count = virDomainInterfaceAddresses(domain, &interfaces, VIR_DOMAIN_INTERFACE_ADDRESSES_SRC_LEASE, 0);
#ifdef VIR_DOMAIN_INTERFACE_ADDRESSES_SRC_ARP
            if (count <= 0)
                count = virDomainInterfaceAddresses(domain, &interfaces, VIR_DOMAIN_INTERFACE_ADDRESSES_SRC_ARP, 0);
#endif
            if (count > 0) {
                for (int i = 0; i < count && ip.empty(); ++i)
                    for (unsigned int j = 0; j < interfaces[i]->naddrs; ++j) {
                        const std::string address = interfaces[i]->addrs[j].addr ? interfaces[i]->addrs[j].addr : "";
                        if (interfaces[i]->addrs[j].type == VIR_IP_ADDR_TYPE_IPV4 && address.rfind("127.", 0) != 0) {
                            ip = address;
                            break;
                        }
                    }
                for (int i = 0; i < count; ++i) virDomainInterfaceFree(interfaces[i]);
                std::free(interfaces);
            }
            return ip;
        };
        return {id, mapped, read_ipv4()};
    }
};
} // namespace

std::unique_ptr<ports::ComputeProvider> make_compute_provider(const std::string& provider_name) {
    if (provider_name == "mock") return std::make_unique<MockProvider>();
    if (provider_name == "libvirt") return std::make_unique<LibvirtProvider>();
    throw std::runtime_error("COMPUTE_PROVIDER must be either 'mock' or 'libvirt'");
}
} // namespace vmaas::providers
