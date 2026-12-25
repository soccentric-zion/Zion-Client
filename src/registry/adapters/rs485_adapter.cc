// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/rs485_adapter.h"
#include "rs485_lib/rs485_lib.h"

namespace zion::client {

Rs485Adapter::Rs485Adapter() : hal_(std::make_unique<Rs485Testing>()) {}
Rs485Adapter::~Rs485Adapter() = default;

std::vector<hal::TestResult> Rs485Adapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "rs485";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
