#pragma once

#include "core/dib0700.h"
#include <cstdint>
#include <vector>

namespace xbox_isdbc {

struct DemodStatus {
    bool has_signal  = false;
    bool has_carrier = false;
    bool has_viterbi = false;
    bool has_sync    = false;
    bool has_lock    = false;
    uint16_t strength = 0;
    float cnr_db = 0.0f;
    uint16_t block_error = 0;
    uint16_t block_count = 0;
};

class Mn88472 {
public:
    static constexpr uint8_t kAddrBank0 = 0x18;
    static constexpr uint8_t kAddrBank1 = 0x1A;
    static constexpr uint8_t kAddrBank2 = 0x1C;

    static constexpr uint32_t kXtalHz = 20500000;
    static constexpr size_t kI2cWrMax = 22;

    explicit Mn88472(Dib0700& bridge);

    static uint32_t ComputeIfRegister(uint32_t if_freq_hz, uint32_t xtal_hz = kXtalHz);
    static float ComputeDvbcCnrDb(uint16_t signal, uint16_t noise);

    bool Probe();
    bool Init(const std::vector<uint8_t>& fw_bytes);
    bool Sleep();

    bool SetFrontendIsdbC(uint32_t if_freq_hz);
    bool ReadStatusIsdbC(DemodStatus& out_status);

private:
    bool ReadReg(uint8_t bank_addr, uint8_t reg, uint8_t& val);
    bool WriteReg(uint8_t bank_addr, uint8_t reg, uint8_t val);
    bool BulkRead(uint8_t bank_addr, uint8_t start_reg, uint8_t* buf, uint16_t len);
    bool BulkWrite(uint8_t bank_addr, uint8_t start_reg, const uint8_t* buf, uint16_t len);

    Dib0700& bridge_;
    bool active_ = false;
    bool isdbc_configured_ = false;
    uint32_t last_if_hz_ = 0;
};

} // namespace xbox_isdbc
