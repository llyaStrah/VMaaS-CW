#pragma once
#include <string>
#include <string_view>

namespace vmaas::domain {
enum class OrderState {
    Pending, Provisioning, Ready, Failed, Deleting, Deleted, Cancelled, Stopping, Stopped, Starting
};

inline std::string_view to_string(OrderState state) {
    switch (state) {
    case OrderState::Pending: return "PENDING";
    case OrderState::Provisioning: return "PROVISIONING";
    case OrderState::Ready: return "READY";
    case OrderState::Failed: return "FAILED";
    case OrderState::Deleting: return "DELETING";
    case OrderState::Deleted: return "DELETED";
    case OrderState::Cancelled: return "CANCELLED";
    case OrderState::Stopping: return "STOPPING";
    case OrderState::Stopped: return "STOPPED";
    case OrderState::Starting: return "STARTING";
    }
    return "UNKNOWN";
}

inline bool can_transition(OrderState from, OrderState to) {
    switch (from) {
    case OrderState::Pending: return to == OrderState::Provisioning || to == OrderState::Failed || to == OrderState::Cancelled;
    case OrderState::Provisioning: return to == OrderState::Ready || to == OrderState::Failed;
    case OrderState::Ready: return to == OrderState::Stopping || to == OrderState::Deleting || to == OrderState::Ready;
    case OrderState::Stopping: return to == OrderState::Stopped || to == OrderState::Failed;
    case OrderState::Stopped: return to == OrderState::Starting || to == OrderState::Deleting;
    case OrderState::Starting: return to == OrderState::Ready || to == OrderState::Failed;
    case OrderState::Deleting: return to == OrderState::Deleted || to == OrderState::Failed;
    case OrderState::Failed:
    case OrderState::Deleted:
    case OrderState::Cancelled: return false;
    }
    return false;
}

struct Order {
    std::string id;
    std::string project_id;
    std::string requested_by;
    std::string image_id;
    std::string flavor_id;
    std::string vm_name;
    OrderState state{OrderState::Pending};
    std::string correlation_id;
};
}
