// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/rpu_adapter.h"
#include "rpu_lib/rpu_lib.h"

namespace zion::client {

RpuAdapter::RpuAdapter() : hal_(std::make_unique<RpuTesting>()) {}
RpuAdapter::~RpuAdapter() = default;

std::vector<hal::TestResult> RpuAdapter::run(int mode,
                                             const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "rpu";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
