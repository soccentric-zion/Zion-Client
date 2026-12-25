// HARDWARE-UNVERIFIED: calls real HAL; correctness requires on-target execution.
#include "registry/adapters/rtc_adapter.h"
#include "rtc_lib/rtc_lib.h"

namespace zion::client {

RtcAdapter::RtcAdapter() : hal_(std::make_unique<RtcTesting>()) {}
RtcAdapter::~RtcAdapter() = default;

std::vector<hal::TestResult> RtcAdapter::run(int mode,
                                                   const std::vector<uint8_t>& config_bytes) {
    (void)config_bytes;
    auto test_names = hal_->getAvailableTests();
    auto results    = hal_->runSelectedTests(test_names);
    for (auto& r : results) {
        if (r.module_id.empty()) r.module_id = "rtc";
    }
    if (mode == 3 /* MONITORING */) {
        for (auto& r : results)
            for (const auto& [k, v] : r.output.metrics)
                r.output.monitoring.emplace(k, v);
    }
    return results;
}

} // namespace zion::client
