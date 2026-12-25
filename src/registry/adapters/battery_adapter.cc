// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/battery_adapter.h"
#include "battery_lib/battery_lib.h"

namespace zion::client {

BatteryAdapter::BatteryAdapter() : hal_(std::make_unique<BatteryTesting>()) {}
BatteryAdapter::~BatteryAdapter() = default;

std::vector<hal::TestResult> BatteryAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "battery";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
