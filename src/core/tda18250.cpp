#include "core/tda18250.h"
#include "core/logger.h"

#include <cstring>

namespace xbox_isdbc {

namespace {

constexpr const char* kTag = "tda18250";

// Register addresses (from tda18250_priv.h)
constexpr uint8_t R00_ID1      = 0x00;
constexpr uint8_t R05_POWER1   = 0x05;
constexpr uint8_t R06_POWER2   = 0x06;
constexpr uint8_t R08_IRQ1     = 0x08;
constexpr uint8_t R0A_IRQ3     = 0x0A;
constexpr uint8_t R0C_AGC11    = 0x0C;
constexpr uint8_t R0D_AGC12    = 0x0D;
constexpr uint8_t R0E_AGC13    = 0x0E;
constexpr uint8_t R0F_AGC14    = 0x0F;
constexpr uint8_t R10_LT1      = 0x10;
constexpr uint8_t R11_LT2      = 0x11;
constexpr uint8_t R12_AGC21    = 0x12;
constexpr uint8_t R13_AGC22    = 0x13;
constexpr uint8_t R14_AGC23    = 0x14;
constexpr uint8_t R16_AGC25    = 0x16;
constexpr uint8_t R17_AGC31    = 0x17;
constexpr uint8_t R18_AGC32    = 0x18;
constexpr uint8_t R19_AGC33    = 0x19;
constexpr uint8_t R1A_AGCK     = 0x1A;
constexpr uint8_t R1E_WI_FI    = 0x1E;
constexpr uint8_t R1F_RF_BPF   = 0x1F;
constexpr uint8_t R20_IR_MIX   = 0x20;
constexpr uint8_t R21_IF_AGC   = 0x21;
constexpr uint8_t R25_REF      = 0x25;
constexpr uint8_t R26_IF       = 0x26;
constexpr uint8_t R27_RF1      = 0x27;
constexpr uint8_t R2A_MSM1     = 0x2A;
constexpr uint8_t R2B_MSM2     = 0x2B;
constexpr uint8_t R2C_PS1      = 0x2C;
constexpr uint8_t R2D_PS2      = 0x2D;
constexpr uint8_t R2E_PS3      = 0x2E;
constexpr uint8_t R30_RSSI2    = 0x30;
constexpr uint8_t R31_IRQ_CTRL = 0x31;
constexpr uint8_t R34_MD1      = 0x34;
constexpr uint8_t R39_SD5      = 0x39;
constexpr uint8_t R3B_REGU     = 0x3B;
constexpr uint8_t R3C_RCCAL1   = 0x3C;
constexpr uint8_t R3F_IRCAL2   = 0x3F;
constexpr uint8_t R40_IRCAL3   = 0x40;
constexpr uint8_t R41_IRCAL4   = 0x41;
constexpr uint8_t R43_PD1      = 0x43;
constexpr uint8_t R44_PD2      = 0x44;
constexpr uint8_t R46_CPUMP    = 0x46;
constexpr uint8_t R47_LNAPOL   = 0x47;
constexpr uint8_t R4B_XTALOSC1 = 0x4B;
constexpr uint8_t R4D_XTALFLX1 = 0x4D;
constexpr uint8_t R4F_XTALFLX3 = 0x4F;
constexpr uint8_t R58_AGC2_UP1 = 0x58;
constexpr uint8_t R59_AGC2_UP2 = 0x59;
constexpr uint8_t R5A_H3H5     = 0x5A;
constexpr uint8_t R5B_AGC_AUTO = 0x5B;
constexpr uint8_t R5C_AGC_DEBUG = 0x5C;

constexpr uint8_t IRQ_CAL     = 0x81;
constexpr uint8_t IRQ_HW_INIT = 0x82;
constexpr uint8_t IRQ_TUNE    = 0x88;

} // namespace

Tda18250::Tda18250(Dib0700& bridge) : bridge_(bridge) {}

bool Tda18250::IsVolatileReg(uint8_t reg) {
    return reg <= 0x0B ||
           reg == R21_IF_AGC ||
           (reg >= R2A_MSM1 && reg <= R2B_MSM2) ||
           (reg >= 0x2F && reg <= R31_IRQ_CTRL) ||
           reg == R34_MD1 ||
           reg >= kCacheSize;
}

void Tda18250::InvalidateCache() {
    reg_valid_.fill(false);
}

bool Tda18250::ReadReg(uint8_t reg, uint8_t& val) {
    if (!IsVolatileReg(reg) && reg_valid_[reg]) {
        val = reg_cache_[reg];
        return true;
    }
    if (!BulkRead(reg, &val, 1)) {
        return false;
    }
    if (!IsVolatileReg(reg)) {
        reg_cache_[reg] = val;
        reg_valid_[reg] = true;
    }
    return true;
}

bool Tda18250::BulkRead(uint8_t start_reg, uint8_t* buf, uint16_t len) {
    I2cMsg msgs[2]{};
    msgs[0].addr = kI2cAddr;
    msgs[0].read = false;
    msgs[0].buf = &start_reg;
    msgs[0].len = 1;

    msgs[1].addr = kI2cAddr;
    msgs[1].read = true;
    msgs[1].buf = buf;
    msgs[1].len = len;
    return bridge_.I2cTransfer(msgs, 2);
}

bool Tda18250::WriteReg(uint8_t reg, uint8_t val) {
    if (!IsVolatileReg(reg) && reg_valid_[reg] && reg_cache_[reg] == val) {
        return true;
    }
    return BulkWrite(reg, &val, 1);
}

bool Tda18250::BulkWrite(uint8_t start_reg, const uint8_t* buf, uint16_t len) {
    if (len > 62) {
        return false;
    }
    uint8_t tx[63]{};
    tx[0] = start_reg;
    if (len > 0) {
        std::memcpy(tx + 1, buf, len);
    }

    I2cMsg msg{};
    msg.addr = kI2cAddr;
    msg.read = false;
    msg.buf = tx;
    msg.len = static_cast<uint16_t>(len + 1);
    if (!bridge_.I2cTransfer(&msg, 1)) {
        return false;
    }
    for (uint16_t i = 0; i < len; ++i) {
        uint16_t r = static_cast<uint16_t>(start_reg) + i;
        if (r < kCacheSize && !IsVolatileReg(static_cast<uint8_t>(r))) {
            reg_cache_[r] = buf[i];
            reg_valid_[r] = true;
        }
    }
    return true;
}

bool Tda18250::WriteBits(uint8_t reg, uint8_t mask, uint8_t val) {
    uint8_t cur = 0;
    if (!ReadReg(reg, cur)) {
        return false;
    }
    uint8_t next = static_cast<uint8_t>((cur & ~mask) | (val & mask));
    if (!IsVolatileReg(reg) && reg_valid_[reg] && next == cur) {
        return true;
    }
    return WriteReg(reg, next);
}

bool Tda18250::PowerControl(bool normal) {
    if (normal) {
        if (!WriteBits(R06_POWER2, 0x07, 0x00)) return false;
        if (!WriteBits(R25_REF, 0xC0, 0xC0)) return false;
    } else {
        if (loopthrough_) {
            if (!WriteBits(R25_REF, 0xC0, 0x80)) return false;
            if (!WriteBits(R06_POWER2, 0x07, 0x02)) return false;
            if (!WriteBits(R10_LT1, 0x80, 0x00)) return false;
        } else {
            if (!WriteBits(R25_REF, 0xC0, 0x80)) return false;
            if (!WriteBits(R06_POWER2, 0x07, 0x01)) return false;
            uint8_t utmp = 0;
            if (!ReadReg(R0D_AGC12, utmp)) return false;
            if (!WriteBits(R0D_AGC12, 0x03, 0x03)) return false;
            if (!WriteBits(R10_LT1, 0x80, 0x80)) return false;
            if (!WriteBits(R0D_AGC12, 0x03, utmp & 0x03)) return false;
        }
    }
    return true;
}

bool Tda18250::WaitForIrq(int max_wait_ms, int step_ms, uint8_t irq_mask) {
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(max_wait_ms);
    while (true) {
        uint8_t irq = 0;
        if (!ReadReg(R08_IRQ1, irq)) {
            return false;
        }
        if ((irq & irq_mask) == irq_mask) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            break;
        }
        ::Sleep(static_cast<DWORD>(step_ms));
    }
    XBOX_LOG_ERR(kTag, "Timeout waiting for IRQ 0x%02X", irq_mask);
    return false;
}

bool Tda18250::Probe() {
    uint8_t chip_id[3]{};
    if (!BulkRead(R00_ID1, chip_id, 3)) {
        XBOX_LOG_ERR(kTag, "Failed to read TDA18250 chip ID");
        return false;
    }

    XBOX_LOG_DBG(kTag, "chip_id=%02X:%02X:%02X", chip_id[0], chip_id[1], chip_id[2]);
    if (chip_id[0] == 0xC7) {
        slave_ = false;
    } else if (chip_id[0] == 0x47) {
        slave_ = true;
    } else {
        XBOX_LOG_ERR(kTag, "Unexpected TDA18250 ID[0]=0x%02X", chip_id[0]);
        return false;
    }

    if (chip_id[1] != 0x4A) {
        XBOX_LOG_ERR(kTag, "Unexpected TDA18250 ID[1]=0x%02X", chip_id[1]);
        return false;
    }

    if (chip_id[2] == 0x20) {
        XBOX_LOG_INFO(kTag, "NXP TDA18250AHN/%s identified", slave_ ? "S" : "M");
    } else if (chip_id[2] == 0x21) {
        XBOX_LOG_INFO(kTag, "NXP TDA18250BHN/%s identified", slave_ ? "S" : "M");
    } else {
        XBOX_LOG_ERR(kTag, "Unexpected TDA18250 ID[2]=0x%02X", chip_id[2]);
        return false;
    }

    if_frequency_khz_ = 0;
    warm_ = false;
    InvalidateCache();
    return PowerControl(false);
}

bool Tda18250::Init() {
    static constexpr uint8_t kInitRegs[][2] = {
        { R0C_AGC11, 0xC7 },
        { R0D_AGC12, 0x5D },
        { R0E_AGC13, 0x40 },
        { R0F_AGC14, 0x0E },
        { R10_LT1, 0x47 },
        { R11_LT2, 0x4E },
        { R12_AGC21, 0x26 },
        { R13_AGC22, 0x60 },
        { R18_AGC32, 0x37 },
        { R19_AGC33, 0x09 },
        { R1A_AGCK, 0x00 },
        { R1E_WI_FI, 0x29 },
        { R1F_RF_BPF, 0x06 },
        { R20_IR_MIX, 0xC6 },
        { R21_IF_AGC, 0x00 },
        { R2C_PS1, 0x75 },
        { R2D_PS2, 0x06 },
        { R2E_PS3, 0x07 },
        { R30_RSSI2, 0x0E },
        { R31_IRQ_CTRL, 0x00 },
        { R39_SD5, 0x00 },
        { R3B_REGU, 0x55 },
        { R3C_RCCAL1, 0xA7 },
        { R3F_IRCAL2, 0x85 },
        { R40_IRCAL3, 0x87 },
        { R41_IRCAL4, 0xC0 },
        { R43_PD1, 0x40 },
        { R44_PD2, 0xC0 },
        { R46_CPUMP, 0x0C },
        { R47_LNAPOL, 0x64 },
        { R4B_XTALOSC1, 0x30 },
        { R59_AGC2_UP2, 0x05 },
        { R5B_AGC_AUTO, 0x07 },
        { R5C_AGC_DEBUG, 0x00 },
    };

    // 27 MHz XTAL settings (reg 0x4D..0x51)
    static constexpr uint8_t kXtal27Regs[5] = { 0x69, 0x78, 0x8D, 0x80, 0x1B };

    if (!PowerControl(true)) {
        return false;
    }
    ::Sleep(20);

    if (!warm_) {
        InvalidateCache();
        for (const auto& kv : kInitRegs) {
            if (!WriteReg(kv[0], kv[1])) {
                return false;
            }
        }
        if (!BulkWrite(R4D_XTALFLX1, kXtal27Regs, 5)) {
            return false;
        }
        if (!WriteBits(R10_LT1, 0x80, loopthrough_ ? 0x00 : 0x80)) {
            return false;
        }

        if (!WriteReg(R0A_IRQ3, IRQ_HW_INIT)) return false;
        if (!WriteReg(R2A_MSM1, 0x70)) return false;
        if (!WriteReg(R2B_MSM2, 0x01)) return false;
        if (!WaitForIrq(500, 10, IRQ_HW_INIT)) return false;

        // Tuner calibration
        if (!WriteReg(R2A_MSM1, 0x02)) return false;
        if (!WriteReg(R2B_MSM2, 0x01)) return false;
        if (!WaitForIrq(500, 10, IRQ_CAL)) return false;

        warm_ = true;
    }

    // Power up LNA
    return WriteBits(R0C_AGC11, 0x80, 0x00);
}

bool Tda18250::Sleep() {
    if (!WriteBits(R0C_AGC11, 0x80, 0x00)) {
        return false;
    }
    if_frequency_khz_ = 0;
    InvalidateCache();
    return PowerControl(false);
}

bool Tda18250::SetAgcIsdbC(uint32_t freq_hz) {
    // Follows tda18250_set_agc() with delivery_system=SYS_DVBC_ANNEX_C and bandwidth_hz=6000000
    if (!WriteBits(R1F_RF_BPF, 0x87, 0x06)) return false;

    uint8_t utmp = (freq_hz < 100000000U) ? 0x80 : 0x00;
    if (!WriteReg(R5A_H3H5, utmp)) return false;

    // AGC1 (bandwidth_hz == 6000000)
    utmp = (freq_hz < 800000000U) ? 6 : 4;
    if (!WriteBits(R0C_AGC11, 0x07, utmp)) return false;

    // AGC2 (bandwidth_hz == 6000000)
    uint8_t utmp2 = 0;
    if (freq_hz < 600000000U) {
        utmp = 18;
        utmp2 = 22;
    } else if (freq_hz < 800000000U) {
        utmp = 16;
        utmp2 = 20;
    } else {
        utmp = 14;
        utmp2 = 16;
    }
    if (!WriteBits(R58_AGC2_UP1, 0x1F, static_cast<uint8_t>(utmp2 + 8))) return false;
    if (!WriteBits(R13_AGC22, 0x1F, utmp)) return false;
    if (!WriteBits(R14_AGC23, 0x1F, utmp2)) return false;

    // DVB-C/QAM AGC25 & AGC21
    if (!WriteBits(R16_AGC25, 0xF8, 90)) return false;
    if (!WriteBits(R12_AGC21, 0x60, (freq_hz > 800000000U) ? 0x40 : 0x20)) return false;

    // AGC3
    if (!WriteReg(R17_AGC31, (7 << 4) | 12)) return false;

    // S2D (DVB-C 6 MHz)
    utmp = (freq_hz > 172544000U && freq_hz < 320000000U) ? 0x04 : 0x02;
    if (!WriteBits(R20_IR_MIX, 0x06, utmp)) return false;

    utmp = (freq_hz < 600000000U) ? 0 : 3;
    if (!WriteBits(R16_AGC25, 0x03, utmp)) return false;

    if (!WriteBits(R0F_AGC14, 0x3F, 0x0C)) return false;

    return true;
}

bool Tda18250::PllCalc(uint32_t freq_hz, uint8_t& rdiv, uint8_t& ndiv, uint8_t& icp) {
    uint8_t uval = 0;
    if (!ReadReg(R34_MD1, uval)) {
        return false;
    }

    uint32_t exp = (uval & 0x70U) >> 4;
    if (exp > 5U) {
        exp = 0U;
    }
    uint32_t lopd = (exp == 0U) ? 1U : (1U << (exp - 1U));
    uint32_t scale = uval & 0x0FU;
    uint64_t fvco = static_cast<uint64_t>(lopd) * scale *
                    ((freq_hz / 1000U) + if_frequency_khz_);

    // TDA18250_XTAL_FREQ_27MHZ
    if (fvco < 6643000ULL) {
        rdiv = 2;
        ndiv = 0;
        icp = 0x05;
    } else if (fvco < 6811000ULL) {
        rdiv = 2;
        ndiv = 0;
        icp = 0x06;
    } else {
        rdiv = 3;
        ndiv = 1;
        icp = 0x02;
    }

    XBOX_LOG_DBG(kTag, "pll_calc: lopd=%u scale=%u fvco=%llu rdiv=%u ndiv=%u icp=%u",
                 lopd, scale, static_cast<unsigned long long>(fvco), rdiv, ndiv, icp);
    return true;
}

bool Tda18250::SetParamsIsdbC(uint32_t freq_hz) {
    if (freq_hz < 42000000U || freq_hz > 870000000U) {
        XBOX_LOG_ERR(kTag, "Frequency %u Hz out of TDA18250 range (42..870 MHz)", freq_hz);
        return false;
    }

    // Patched DVBC_6 table from kiwi-93/xbox-one-isdbc-dkms (true 6 MHz IF filter centered at 3950 kHz)
    static constexpr uint8_t kReg[16] = {
        0x22, 0x23, 0x24, 0x21, 0x0D, 0x0C, 0x0F, 0x14,
        0x0E, 0x12, 0x58, 0x59, 0x1A, 0x19, 0x1E, 0x30
    };
    static constexpr uint8_t kMask[16] = {
        0x77, 0xFF, 0xFF, 0x87, 0xF0, 0x78, 0x07, 0xE0,
        0x60, 0x0F, 0x60, 0x0F, 0x33, 0x30, 0x80, 0x06
    };
    static constexpr uint8_t kDvbc6[16] = {
        0x51, 0x03, 0x83, 0x82, 0x50, 0x00, 0x06, 0x60,
        0x40, 0x0E, 0x60, 0x05, 0x33, 0x10, 0x00, 0x04
    };

    for (size_t i = 0; i < 16; ++i) {
        if (!WriteBits(kReg[i], kMask[i], kDvbc6[i])) {
            return false;
        }
    }

    if (if_frequency_khz_ != kIsdbCIfKhz) {
        uint8_t if_reg = static_cast<uint8_t>((kIsdbCIfKhz + 25U) / 50U); // 3950 -> 79 (0x4F)
        if (!WriteReg(R26_IF, if_reg)) {
            return false;
        }
        if_frequency_khz_ = kIsdbCIfKhz;
    }

    if (!SetAgcIsdbC(freq_hz)) return false;

    if (!WriteBits(R1A_AGCK, 0x03, 0x01)) return false;
    if (!WriteBits(R14_AGC23, 0x40, 0x00)) return false;

    const uint32_t freq_khz = freq_hz / 1000U;
    uint8_t rf_buf[3]{
        static_cast<uint8_t>((freq_khz >> 16) & 0xFF),
        static_cast<uint8_t>((freq_khz >> 8) & 0xFF),
        static_cast<uint8_t>(freq_khz & 0xFF)
    };
    if (!BulkWrite(R27_RF1, rf_buf, 3)) return false;

    if (!WriteReg(R0A_IRQ3, IRQ_TUNE)) return false;

    // Initial tune
    if (!WriteReg(R2A_MSM1, 0x01)) return false;
    if (!WriteReg(R2B_MSM2, 0x01)) return false;
    if (!WaitForIrq(500, 5, IRQ_TUNE)) return false;

    uint8_t rdiv = 0, ndiv = 0, icp = 0;
    if (!PllCalc(freq_hz, rdiv, ndiv, icp)) return false;

    if (!WriteBits(R4F_XTALFLX3, 0xE0, static_cast<uint8_t>((rdiv << 6) | (ndiv << 5)))) return false;

    if (!WriteReg(R0A_IRQ3, IRQ_TUNE)) return false;
    if (!WriteBits(R46_CPUMP, 0x07, 0x00)) return false;
    if (!WriteBits(R39_SD5, 0x03, 0x00)) return false;

    // Second tune
    if (!WriteReg(R2A_MSM1, 0x01)) return false;
    if (!WriteReg(R2B_MSM2, 0x01)) return false;
    if (!WaitForIrq(500, 5, IRQ_TUNE)) return false;

    ::Sleep(20);
    if (!WriteBits(R2B_MSM2, 0x04, 0x04)) return false;
    ::Sleep(20);

    // Restore AGCK & charge pump
    if (!WriteBits(R1A_AGCK, 0x03, 0x03)) return false;
    if (!WriteBits(R14_AGC23, 0x40, 0x40)) return false;
    if (!WriteBits(R46_CPUMP, 0x07, icp)) return false;

    return true;
}

} // namespace xbox_isdbc
