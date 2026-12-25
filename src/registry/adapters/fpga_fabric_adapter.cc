// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/fpga_fabric_adapter.h"
#include "fpga_fabric_lib/fpga_fabric_lib.h"

namespace zion::client {

FpgaFabricAdapter::FpgaFabricAdapter() : hal_(std::make_unique<FpgaFabricTesting>()) {}
FpgaFabricAdapter::~FpgaFabricAdapter() = default;

std::vector<hal::TestResult> FpgaFabricAdapter::run(int mode,
                                                    const std::vector<uint8_t>& config_bytes) {
    auto test_names = chosen_tests(config_bytes, hal_->getAvailableTests());
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "fpga_fabric";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
