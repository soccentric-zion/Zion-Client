#pragma once
#include "registry/AdapterBase.h"
#include <memory>
#include <vector>

class FpgaFabricTesting;  // forward declaration

namespace zion::client {

class FpgaFabricAdapter final : public AdapterBase {
public:
    FpgaFabricAdapter();
    ~FpgaFabricAdapter() override;
    std::string module_id() const override { return "fpga_fabric"; }
    std::vector<hal::TestResult> run(int mode,
                                      const std::vector<uint8_t>& config_bytes) override;
private:
    std::unique_ptr<FpgaFabricTesting> hal_;
};

} // namespace zion::client
