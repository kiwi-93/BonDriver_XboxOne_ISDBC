#pragma once

#include "core/dib0700.h"
#include <array>
#include <cstdint>

namespace xbox_isdbc {

class Tda18250 {
public:
    static constexpr uint8_t kI2cAddr = 0x60;
    static constexpr uint8_t kXtal27MHz = 3;
    static constexpr uint16_t kIsdbCIfKhz = 3950;
    static constexpr size_t kCacheSize = 96;

    explicit Tda18250(Dib0700& bridge);

    static bool IsVolatileReg(uint8_t reg);

    bool Probe();
    bool Init();
    bool Sleep();

    // Configures TDA18250 for Japanese 6 MHz ISDB-C (IF = 3950 kHz, DVBC_6 filter).
    bool SetParamsIsdbC(uint32_t freq_hz);

    uint32_t GetIfFrequencyHz() const { return static_cast<uint32_t>(if_frequency_khz_) * 1000U; }

private:
    bool ReadReg(uint8_t reg, uint8_t& val);
    bool BulkRead(uint8_t start_reg, uint8_t* buf, uint16_t len);
    bool WriteReg(uint8_t reg, uint8_t val);
    bool BulkWrite(uint8_t start_reg, const uint8_t* buf, uint16_t len);
    bool WriteBits(uint8_t reg, uint8_t mask, uint8_t val);

    bool PowerControl(bool normal);
    bool WaitForIrq(int max_wait_ms, int step_ms, uint8_t irq_mask);
    bool SetAgcIsdbC(uint32_t freq_hz);
    bool PllCalc(uint32_t freq_hz, uint8_t& rdiv, uint8_t& ndiv, uint8_t& icp);
    void InvalidateCache();

    Dib0700& bridge_;
    uint16_t if_frequency_khz_ = 0;
    bool warm_ = false;
    bool slave_ = false;
    bool loopthrough_ = true;
    std::array<uint8_t, kCacheSize> reg_cache_{};
    std::array<bool, kCacheSize> reg_valid_{};
};

} // namespace xbox_isdbc
