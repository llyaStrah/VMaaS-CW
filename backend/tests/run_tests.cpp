#include <iostream>

int order_transition_tests();
int security_tests();

int main() {
    const int transitions = order_transition_tests();
    const int security = security_tests();
    if (transitions != 0 || security != 0) {
        std::cerr << "unit tests failed" << std::endl;
        return 1;
    }
    std::cout << "all unit tests passed" << std::endl;
    return 0;
}
