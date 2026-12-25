// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/accelerometer_adapter.h"
#include "accelerometer_lib/accelerometer_lib.h"

namespace zion::client {

AccelerometerAdapter::AccelerometerAdapter() : hal_(std::make_unique<AccelerometerTesting>()) {}
AccelerometerAdapter::~AccelerometerAdapter() = default;

std::vector<hal::TestResult> AccelerometerAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "accelerometer";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
