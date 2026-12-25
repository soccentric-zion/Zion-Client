// registry/adapters/system_integration_adapter.cc — system_integration HAL module adapter.
// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.

#include "registry/adapters/system_integration_adapter.h"
#include "system_integration_lib/system_integration_lib.h"

namespace zion::client {

SystemIntegrationAdapter::SystemIntegrationAdapter() : hal_(std::make_unique<SystemIntegrationTesting>()) {}
SystemIntegrationAdapter::~SystemIntegrationAdapter() = default;

std::vector<hal::TestResult> SystemIntegrationAdapter::run(int mode,
                                                      const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "system_integration";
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
