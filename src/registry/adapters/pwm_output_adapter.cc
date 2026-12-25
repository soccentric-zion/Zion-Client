// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/pwm_output_adapter.h"
#include "pwm_output_lib/pwm_output_lib.h"

namespace zion::client {

PwmOutputAdapter::PwmOutputAdapter() : hal_(std::make_unique<PwmOutputTesting>()) {}
PwmOutputAdapter::~PwmOutputAdapter() = default;

std::vector<hal::TestResult> PwmOutputAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "pwm_output";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
