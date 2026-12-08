#include "core/mn88472.h"
#include "core/logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace xbox_isdbc {

namespace {
constexpr const char* kTag = "mn88472";
} // namespace

Mn88472::Mn88472(Dib0700& bridge) : bridge_(bridge) {}

uint32_t Mn88472::ComputeIfRegister(uint32_t if_freq_hz, uint32_t xtal_hz) {
    // DIV_ROUND_CLOSEST_ULL((u64)if_frequency * 0x1000000, dev->clk)
    return static_cast<uint32_t>(
        (static_cast<uint64_t>(if_freq_hz) * 0x1000000ULL + (xtal_hz / 2ULL)) / xtal_hz);
}

float Mn88472::ComputeDvbcCnrDb(uint16_t signal, uint16_t noise) {
    if (signal == 0 || noise == 0) {
        return 0.0f;
    }
    // CNR[dB] = 10 * log10(8 * (signal / noise))
    return 10.0f * std::log10f(8.0f * static_cast<float>(signal) / static_cast<float>(noise));
}

bool Mn88472::ReadReg(uint8_t bank_addr, uint8_t reg, uint8_t& val) {
    I2cMsg msgs[2]{};
    msgs[0].addr = bank_addr;
    msgs[0].read = false;
    msgs[0].buf = &reg;
    msgs[0].len = 1;

    msgs[1].addr = bank_addr;
    msgs[1].read = true;
    msgs[1].buf = &val;
    msgs[1].len = 1;
    return bridge_.I2cTransfer(msgs, 2);
}

bool Mn88472::WriteReg(uint8_t bank_addr, uint8_t reg, uint8_t val) {
    uint8_t tx[2]{ reg, val };
    I2cMsg msg{};
    msg.addr = bank_addr;
    msg.read = false;
    msg.buf = tx;
    msg.len = 2;
    return bridge_.I2cTransfer(&msg, 1);
}

bool Mn88472::BulkRead(uint8_t bank_addr, uint8_t start_reg, uint8_t* buf, uint16_t len) {
    if (bank_addr == kAddrBank2 && len > 1) {
        // Bank 2 does NOT support sequential I/O; read one byte at a time.
        for (uint16_t i = 0; i < len; ++i) {
            if (!ReadReg(bank_addr, static_cast<uint8_t>(start_reg + i), buf[i])) {
                return false;
            }
        }
        return true;
    }

    I2cMsg msgs[2]{};
    msgs[0].addr = bank_addr;
    msgs[0].read = false;
    msgs[0].buf = &start_reg;
    msgs[0].len = 1;

    msgs[1].addr = bank_addr;
    msgs[1].read = true;
    msgs[1].buf = buf;
    msgs[1].len = len;
    return bridge_.I2cTransfer(msgs, 2);
}

bool Mn88472::BulkWrite(uint8_t bank_addr, uint8_t start_reg, const uint8_t* buf, uint16_t len) {
    if (bank_addr == kAddrBank2 && len > 1) {
        for (uint16_t i = 0; i < len; ++i) {
            if (!WriteReg(bank_addr, static_cast<uint8_t>(start_reg + i), buf[i])) {
                return false;
            }
        }
        return true;
    }

    if (len > 62) {
        return false;
    }
    uint8_t tx[63]{};
    tx[0] = start_reg;
    if (len > 0) {
        std::memcpy(tx + 1, buf, len);
    }

    I2cMsg msg{};
    msg.addr = bank_addr;
    msg.read = false;
    msg.buf = tx;
    msg.len = static_cast<uint16_t>(len + 1);
    return bridge_.I2cTransfer(&msg, 1);
}

bool Mn88472::Probe() {
    uint8_t chip_id = 0;
    if (!ReadReg(kAddrBank2, 0xFF, chip_id)) {
        XBOX_LOG_ERR(kTag, "Failed to read MN88472 chip ID");
        return false;
    }
    XBOX_LOG_DBG(kTag, "MN88472 chip_id=0x%02X", chip_id);
    if (chip_id != 0x02) {
        XBOX_LOG_ERR(kTag, "Unexpected MN88472 chip ID 0x%02X (expected 0x02)", chip_id);
        return false;
    }

    // Sleep because chip is active by default
    if (!WriteReg(kAddrBank2, 0x05, 0x3E)) {
        return false;
    }

    XBOX_LOG_INFO(kTag, "Panasonic MN88472 identified");
    return true;
}

bool Mn88472::Init(const std::vector<uint8_t>& fw_bytes) {
    isdbc_configured_ = false;
    last_if_hz_ = 0;

    // Power up
    if (!WriteReg(kAddrBank2, 0x05, 0x00)) return false;
    if (!WriteReg(kAddrBank2, 0x0B, 0x00)) return false;
    if (!WriteReg(kAddrBank2, 0x0C, 0x00)) return false;

    // Check if firmware is already running
    uint8_t fw_status = 0;
    if (!ReadReg(kAddrBank0, 0xF5, fw_status)) {
        return false;
    }

    if ((fw_status & 0x01) != 0) {
        if (fw_bytes.empty()) {
            XBOX_LOG_ERR(kTag, "MN88472 firmware buffer is empty");
            return false;
        }
        XBOX_LOG_INFO(kTag, "Downloading MN88472 firmware (%zu bytes)...", fw_bytes.size());

        if (!WriteReg(kAddrBank0, 0xF5, 0x03)) {
            return false;
        }

        const size_t max_chunk = kI2cWrMax - 1; // 21 bytes
        size_t offset = 0;
        while (offset < fw_bytes.size()) {
            const uint16_t chunk = static_cast<uint16_t>((std::min)(max_chunk, fw_bytes.size() - offset));
            if (!BulkWrite(kAddrBank0, 0xF6, fw_bytes.data() + offset, chunk)) {
                XBOX_LOG_ERR(kTag, "MN88472 firmware chunk write failed at %zu", offset);
                return false;
            }
            offset += chunk;
        }

        uint8_t parity = 0;
        if (!ReadReg(kAddrBank0, 0xF8, parity)) {
            return false;
        }
        if ((parity & 0x10) != 0) {
            XBOX_LOG_ERR(kTag, "MN88472 firmware parity check failed (0xF8=0x%02X)", parity);
            return false;
        }

        if (!WriteReg(kAddrBank0, 0xF5, 0x00)) {
            return false;
        }
        XBOX_LOG_INFO(kTag, "MN88472 firmware running");
    } else {
        XBOX_LOG_INFO(kTag, "MN88472 firmware already warm");
    }

    // TS config: PARALLEL_TS_MODE (0x00), FIXED_TS_CLOCK (0xE1)
    if (!WriteReg(kAddrBank2, 0x08, 0x00)) return false;
    if (!WriteReg(kAddrBank0, 0xD9, 0xE1)) return false;

    active_ = true;
    return true;
}

bool Mn88472::Sleep() {
    active_ = false;
    isdbc_configured_ = false;
    last_if_hz_ = 0;
    if (!WriteReg(kAddrBank2, 0x0C, 0x30)) return false;
    if (!WriteReg(kAddrBank2, 0x0B, 0x30)) return false;
    if (!WriteReg(kAddrBank2, 0x05, 0x3E)) return false;
    return true;
}

bool Mn88472::SetFrontendIsdbC(uint32_t if_freq_hz) {
    if (!active_) {
        XBOX_LOG_ERR(kTag, "SetFrontendIsdbC called while inactive");
        return false;
    }

    if (!isdbc_configured_ || last_if_hz_ != if_freq_hz) {
        // SYS_DVBC_ANNEX_C / SYS_DVBC_ANNEX_A demod setup
        if (!WriteReg(kAddrBank2, 0x00, 0x66)) return false;
        if (!WriteReg(kAddrBank2, 0x01, 0x00)) return false;
        if (!WriteReg(kAddrBank2, 0x02, 0x01)) return false;
        if (!WriteReg(kAddrBank2, 0x03, 0x04)) return false; // DVB-C
        if (!WriteReg(kAddrBank2, 0x04, 0x00)) return false;

        const uint32_t if_reg = ComputeIfRegister(if_freq_hz, kXtalHz);
        if (!WriteReg(kAddrBank2, 0x10, static_cast<uint8_t>((if_reg >> 16) & 0xFF))) return false;
        if (!WriteReg(kAddrBank2, 0x11, static_cast<uint8_t>((if_reg >> 8) & 0xFF))) return false;
        if (!WriteReg(kAddrBank2, 0x12, static_cast<uint8_t>(if_reg & 0xFF))) return false;

        if (!WriteReg(kAddrBank0, 0xB4, 0x00)) return false;
        if (!WriteReg(kAddrBank0, 0xCD, 0x17)) return false;
        if (!WriteReg(kAddrBank0, 0xD4, 0x09)) return false;
        if (!WriteReg(kAddrBank0, 0xD6, 0x48)) return false;

        isdbc_configured_ = true;
        last_if_hz_ = if_freq_hz;
    }

    // Reset FSM
    if (!WriteReg(kAddrBank2, 0xF8, 0x9F)) return false;

    return true;
}

bool Mn88472::ReadStatusIsdbC(DemodStatus& out_status) {
    out_status = DemodStatus{};
    if (!active_) {
        return false;
    }

    uint8_t reg_status = 0;
    if (!ReadReg(kAddrBank1, 0x84, reg_status)) {
        return false;
    }

    if ((reg_status & 0x0F) >= 0x08) {
        out_status.has_signal  = true;
        out_status.has_carrier = true;
        out_status.has_viterbi = true;
        out_status.has_sync    = true;
        out_status.has_lock    = true;
    }

    if (out_status.has_signal) {
        uint8_t sbuf[2]{};
        if (BulkRead(kAddrBank2, 0x8E, sbuf, 2)) {
            out_status.strength = static_cast<uint16_t>((sbuf[0] << 8) | sbuf[1] | (sbuf[0] >> 2));
        }
    }

    if (out_status.has_viterbi) {
        uint8_t cbuf[4]{};
        if (BulkRead(kAddrBank1, 0xA1, cbuf, 4)) {
            uint16_t sig = static_cast<uint16_t>((cbuf[0] << 8) | cbuf[1]);
            uint16_t noi = static_cast<uint16_t>((cbuf[2] << 8) | cbuf[3]);
            out_status.cnr_db = ComputeDvbcCnrDb(sig, noi);
            XBOX_LOG_DBG(kTag, "CNR raw: %02X %02X %02X %02X (sig=%u noi=%u -> %.2f dB)",
                         cbuf[0], cbuf[1], cbuf[2], cbuf[3], sig, noi, out_status.cnr_db);
        }
    }

    if (out_status.has_sync) {
        uint8_t pbuf[4]{};
        if (BulkRead(kAddrBank0, 0xE1, pbuf, 4)) {
            out_status.block_error = static_cast<uint16_t>((pbuf[0] << 8) | pbuf[1]);
            out_status.block_count = static_cast<uint16_t>((pbuf[2] << 8) | pbuf[3]);
        }
    }

    return true;
}

} // namespace xbox_isdbc
