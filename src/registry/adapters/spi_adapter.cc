// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/spi_adapter.h"
#include "spi_lib/spi_lib.h"

namespace zion::client {

SpiAdapter::SpiAdapter() : hal_(std::make_unique<SpiTesting>()) {}
SpiAdapter::~SpiAdapter() = default;

std::vector<hal::TestResult> SpiAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "spi";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
