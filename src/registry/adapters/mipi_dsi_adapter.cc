// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/mipi_dsi_adapter.h"
#include "mipi_dsi_lib/mipi_dsi_lib.h"

namespace zion::client {

MipiDsiAdapter::MipiDsiAdapter() : hal_(std::make_unique<MipiDsiTesting>()) {}
MipiDsiAdapter::~MipiDsiAdapter() = default;

std::vector<hal::TestResult> MipiDsiAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "mipi_dsi";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
