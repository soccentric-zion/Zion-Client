// registry/adapters/gpu_adapter.cc — gpu HAL module adapter.
// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.

#include "registry/adapters/gpu_adapter.h"
#include "gpu_lib/gpu_lib.h"

namespace zion::client {

GpuAdapter::GpuAdapter() : hal_(std::make_unique<GpuTesting>()) {}
GpuAdapter::~GpuAdapter() = default;

std::vector<hal::TestResult> GpuAdapter::run(int mode,
                                                      const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "gpu";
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
