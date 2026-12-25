// registry/adapters/communication_interface_adapter.cc — communication_interface HAL module adapter.
// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.

#include "registry/adapters/communication_interface_adapter.h"
#include "communication_interface_lib/communication_interface_lib.h"

namespace zion::client {

CommunicationInterfaceAdapter::CommunicationInterfaceAdapter() : hal_(std::make_unique<CommunicationInterfaceTesting>()) {}
CommunicationInterfaceAdapter::~CommunicationInterfaceAdapter() = default;

std::vector<hal::TestResult> CommunicationInterfaceAdapter::run(int mode,
                                                      const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "communication_interface";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results) {
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
        }
    }
    return results;
}

} // namespace zion::client
