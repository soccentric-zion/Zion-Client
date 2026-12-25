// registry/adapters/functional_safety_adapter.cc — functional_safety HAL module adapter.
// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.

#include "registry/adapters/functional_safety_adapter.h"
#include "functional_safety_lib/functional_safety_lib.h"

#include <algorithm>

namespace zion::client {

FunctionalSafetyAdapter::FunctionalSafetyAdapter() : hal_(std::make_unique<FunctionalSafetyTesting>()) {}
FunctionalSafetyAdapter::~FunctionalSafetyAdapter() = default;

std::vector<hal::TestResult> FunctionalSafetyAdapter::run(int mode,
                                                      const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "functional_safety";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results) {
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
        }
    }
    if (mode == 4 /* EVENT_BASED */) {
        bool event = std::any_of(results.begin(), results.end(),
            [](const hal::TestResult& r) {
                return r.output.status != hal::Status::PASS;
            });
        if (!event) return {};
    }
    return results;
}

} // namespace zion::client
