// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/can_bus_adapter.h"
#include "can_bus_lib/can_bus_lib.h"

namespace zion::client {

CanBusAdapter::CanBusAdapter() : hal_(std::make_unique<CanBusTesting>()) {}
CanBusAdapter::~CanBusAdapter() = default;

std::vector<hal::TestResult> CanBusAdapter::run(int mode,
                                                const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "can_bus";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
