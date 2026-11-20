#include "vmaas/domain/order.hpp"

#include <iostream>

namespace {
int expect(bool condition, const char* message) {
    if (condition) return 0;
    std::cerr << message << std::endl;
    return 1;
}
}

int order_transition_tests() {
    using vmaas::domain::OrderState;
    using vmaas::domain::can_transition;
    int failed = 0;
    failed += expect(can_transition(OrderState::Pending, OrderState::Provisioning), "pending should start provisioning");
    failed += expect(can_transition(OrderState::Provisioning, OrderState::Ready), "provisioning should become ready");
    failed += expect(can_transition(OrderState::Provisioning, OrderState::Failed), "provisioning should be allowed to fail");
    failed += expect(can_transition(OrderState::Ready, OrderState::Stopping), "ready VM should stop");
    failed += expect(can_transition(OrderState::Stopping, OrderState::Stopped), "stopping should become stopped");
    failed += expect(can_transition(OrderState::Stopped, OrderState::Starting), "stopped VM should start");
    failed += expect(can_transition(OrderState::Starting, OrderState::Ready), "starting should become ready");
    failed += expect(can_transition(OrderState::Ready, OrderState::Deleting), "ready VM should be deletable");
    failed += expect(can_transition(OrderState::Stopped, OrderState::Deleting), "stopped VM should be deletable");
    failed += expect(can_transition(OrderState::Deleting, OrderState::Deleted), "deleting should become deleted");
    failed += expect(!can_transition(OrderState::Ready, OrderState::Pending), "ready order must not return to pending");
    failed += expect(!can_transition(OrderState::Failed, OrderState::Ready), "failed order must not become ready");
    failed += expect(!can_transition(OrderState::Deleted, OrderState::Ready), "deleted order is terminal");
    if (failed) {
        std::cerr << "order transition tests failed" << std::endl;
        return 1;
    }
    std::cout << "order transition tests passed" << std::endl;
    return 0;
}
