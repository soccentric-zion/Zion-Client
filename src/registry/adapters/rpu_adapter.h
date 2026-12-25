#pragma once
#include "registry/AdapterBase.h"
#include <memory>
#include <vector>

class RpuTesting;  // forward declaration

namespace zion::client {

class RpuAdapter final : public AdapterBase {
public:
    RpuAdapter();
    ~RpuAdapter() override;
    std::string module_id() const override { return "rpu"; }
    std::vector<hal::TestResult> run(int mode,
                                      const std::vector<uint8_t>& config_bytes) override;
private:
    std::unique_ptr<RpuTesting> hal_;
};

} // namespace zion::client
