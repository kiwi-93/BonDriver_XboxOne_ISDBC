#include "core/dib0700.h"
#include "core/logger.h"

#include <cstring>

namespace xbox_isdbc {

namespace {

constexpr const char* kTag = "dib0700";
constexpr uint8_t kVendorOut = 0x40; // USB_TYPE_VENDOR | USB_DIR_OUT
constexpr uint8_t kVendorIn  = 0x40; // ControlIn sets 0x80 internally

uint32_t ReadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

} // namespace

Dib0700::Dib0700(UsbDevice& usb) : usb_(usb) {}

int Dib0700::ParseNextHexline(const uint8_t* fw_data, size_t fw_size, size_t offset, Dib0700Hexline& out_hx) {
    if (offset >= fw_size) {
        return 0;
    }
    if (!fw_data || offset + 4 >= fw_size) {
        return -1;
    }

    const uint8_t* b = fw_data + offset;
    std::memset(&out_hx, 0, sizeof(out_hx));

    out_hx.len = b[0];
    if (offset + static_cast<size_t>(out_hx.len) + 4 >= fw_size) {
        return -1;
    }

    out_hx.addr = static_cast<uint32_t>(b[1]) | (static_cast<uint32_t>(b[2]) << 8);
    out_hx.type = b[3];

    if (out_hx.type == 0x04) {
        if (out_hx.len < 2) {
            return -1;
        }
        out_hx.addr |= (static_cast<uint32_t>(b[4]) << 24) | (static_cast<uint32_t>(b[5]) << 16);
    }

    if (out_hx.len > 0) {
        std::memcpy(out_hx.data, &b[4], out_hx.len);
    }
    out_hx.chk = b[4 + out_hx.len];

    size_t next_offset = offset + static_cast<size_t>(out_hx.len) + 5;
    return static_cast<int>(next_offset);
}

bool Dib0700::GetVersion(uint32_t* hw_version, uint32_t* rom_version,
                         uint32_t* fw_version, uint32_t* fw_type) {
    uint8_t buf[16]{};
    int actual = 0;
    if (!usb_.ControlIn(kVendorIn, kReqGetVersion, 0, 0, buf, sizeof(buf), &actual, 2000)) {
        return false;
    }
    if (actual <= 0) {
        return false;
    }

    uint32_t hw  = ReadBe32(buf + 0);
    uint32_t rom = ReadBe32(buf + 4);
    uint32_t fw  = ReadBe32(buf + 8);
    uint32_t typ = ReadBe32(buf + 12);

    fw_version_ = fw;
    if (hw_version)  *hw_version = hw;
    if (rom_version) *rom_version = rom;
    if (fw_version)  *fw_version = fw;
    if (fw_type)     *fw_type = typ;
    return true;
}

bool Dib0700::IsCold() {
    uint32_t hw = 0, rom = 0, fw = 0, typ = 0;
    if (!GetVersion(&hw, &rom, &fw, &typ)) {
        return true;
    }
    XBOX_LOG_INFO(kTag, "Device warm: hw=0x%08X rom=%u fw=0x%08X type=%u", hw, rom, fw, typ);
    return (fw == 0);
}

bool Dib0700::JumpRam(uint32_t address) {
    uint8_t buf[8]{};
    buf[0] = kReqJumpram;
    buf[1] = 0;
    buf[2] = 0;
    buf[3] = 0;
    buf[4] = static_cast<uint8_t>((address >> 24) & 0xFF);
    buf[5] = static_cast<uint8_t>((address >> 16) & 0xFF);
    buf[6] = static_cast<uint8_t>((address >> 8) & 0xFF);
    buf[7] = static_cast<uint8_t>(address & 0xFF);

    size_t transferred = 0;
    if (!usb_.BulkOut(kBulkOutEp, buf, sizeof(buf), &transferred, 1000) || transferred != sizeof(buf)) {
        XBOX_LOG_ERR(kTag, "JumpRam(0x%08X) failed", address);
        return false;
    }
    return true;
}

bool Dib0700::DownloadFirmware(const std::vector<uint8_t>& fw_bytes) {
    if (fw_bytes.empty()) {
        XBOX_LOG_ERR(kTag, "Empty firmware buffer");
        return false;
    }

    XBOX_LOG_INFO(kTag, "Downloading DiB0700 firmware (%zu bytes)...", fw_bytes.size());

    uint8_t buf[260]{};
    Dib0700Hexline hx{};
    size_t pos = 0;
    int ret = 0;

    while ((ret = ParseNextHexline(fw_bytes.data(), fw_bytes.size(), pos, hx)) > 0) {
        pos = static_cast<size_t>(ret);
        buf[0] = hx.len;
        buf[1] = static_cast<uint8_t>((hx.addr >> 8) & 0xFF);
        buf[2] = static_cast<uint8_t>(hx.addr & 0xFF);
        buf[3] = hx.type;
        if (hx.len > 0) {
            std::memcpy(&buf[4], hx.data, hx.len);
        }
        buf[4 + hx.len] = hx.chk;

        size_t xfer_len = static_cast<size_t>(hx.len) + 5;
        if (!usb_.BulkOut(kBulkOutEp, buf, xfer_len, nullptr, 1000)) {
            XBOX_LOG_ERR(kTag, "Firmware bulk write failed at offset %zu", pos);
            return false;
        }
    }

    if (ret < 0) {
        XBOX_LOG_ERR(kTag, "Malformed DiB0700 firmware hexline at offset %zu", pos);
        return false;
    }

    if (!JumpRam(0x70000000U)) {
        return false;
    }

    Sleep(500);

    uint32_t hw = 0, rom = 0, fw = 0, typ = 0;
    if (!GetVersion(&hw, &rom, &fw, &typ)) {
        XBOX_LOG_ERR(kTag, "GET_VERSION failed after firmware boot");
        return false;
    }
    XBOX_LOG_INFO(kTag, "DiB0700 firmware booted: hw=0x%08X rom=%u fw=0x%08X type=%u", hw, rom, fw, typ);
    return true;
}

bool Dib0700::SetGpio(uint8_t gpio, uint8_t dir, uint8_t val) {
    uint8_t buf[3]{
        kReqSetGpio,
        gpio,
        static_cast<uint8_t>(((dir & 0x01) << 7) | ((val & 0x01) << 6))
    };
    return usb_.ControlOut(kVendorOut, kReqSetGpio, 0, 0, buf, sizeof(buf), 2000);
}

bool Dib0700::InitXboxOneGpios() {
    XBOX_LOG_DBG(kTag, "Initializing Xbox One tuner GPIOs (FE power + demod reset)");

    // Frontend power enable (GPIO6)
    if (!SetGpio(kGpio6, kGpioOut, 0)) return false;
    Sleep(30);
    if (!SetGpio(kGpio6, kGpioOut, 1)) return false;
    Sleep(30);

    // Demodulator reset (GPIO10)
    if (!SetGpio(kGpio10, kGpioOut, 1)) return false;
    Sleep(30);
    if (!SetGpio(kGpio10, kGpioOut, 0)) return false;
    Sleep(30);
    if (!SetGpio(kGpio10, kGpioOut, 1)) return false;
    Sleep(30);

    return true;
}

bool Dib0700::I2cTransfer(I2cMsg* msgs, size_t num_msgs) {
    if (!msgs || num_msgs == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(i2c_mutex_);

    constexpr uint8_t kBusMode = 1; // frontend bus
    constexpr uint8_t kGenMode = 0; // master i2c
    const uint16_t bus_bits = ((kGenMode << 6) & 0xC0) | ((kBusMode << 4) & 0x30);

    uint8_t tx_buf[255]{};

    for (size_t i = 0; i < num_msgs; ++i) {
        const uint8_t en_start = (i == 0 || !msgs[i].no_start) ? 1 : 0;
        const uint8_t en_stop  = (i == num_msgs - 1) ? 1 : 0;

        if (msgs[i].len > 63 || !msgs[i].buf) {
            XBOX_LOG_ERR(kTag, "Invalid I2C message length %u", msgs[i].len);
            return false;
        }

        if (msgs[i].read) {
            const uint8_t i2c_dest = static_cast<uint8_t>(msgs[i].addr << 1);
            const uint16_t value = static_cast<uint16_t>(
                (((en_start << 7) | (en_stop << 6) | (msgs[i].len & 0x3F)) << 8) | i2c_dest);
            const uint16_t index = bus_bits;

            int actual = 0;
            if (!usb_.ControlIn(kVendorIn, kReqNewI2cRead, value, index,
                                msgs[i].buf, msgs[i].len, &actual, 2000) ||
                actual != msgs[i].len) {
                XBOX_LOG_DBG(kTag, "I2C read failed addr=0x%02X len=%u actual=%d",
                             msgs[i].addr, msgs[i].len, actual);
                return false;
            }
        } else {
            tx_buf[0] = kReqNewI2cWrite;
            tx_buf[1] = static_cast<uint8_t>(msgs[i].addr << 1);
            tx_buf[2] = static_cast<uint8_t>((en_start << 7) | (en_stop << 6) | (msgs[i].len & 0x3F));
            tx_buf[3] = static_cast<uint8_t>(bus_bits);
            if (msgs[i].len > 0) {
                std::memcpy(&tx_buf[4], msgs[i].buf, msgs[i].len);
            }

            if (!usb_.ControlOut(kVendorOut, kReqNewI2cWrite, 0, 0,
                                 tx_buf, static_cast<uint16_t>(msgs[i].len + 4), 2000)) {
                XBOX_LOG_DBG(kTag, "I2C write failed addr=0x%02X len=%u", msgs[i].addr, msgs[i].len);
                return false;
            }
        }
    }

    return true;
}

bool Dib0700::SetUsbXferLen(uint16_t nb_ts_packets) {
    if (fw_version_ < 0x10201U) {
        return true;
    }
    uint8_t buf[3]{
        kReqSetUsbXferLen,
        static_cast<uint8_t>((nb_ts_packets >> 8) & 0xFF),
        static_cast<uint8_t>(nb_ts_packets & 0xFF)
    };
    return usb_.ControlOut(kVendorOut, kReqSetUsbXferLen, 0, 0, buf, sizeof(buf), 2000);
}

bool Dib0700::SetStreaming(bool enable, uint16_t nb_ts_packets) {
    if (enable && fw_version_ >= 0x10201U) {
        if (!SetUsbXferLen(nb_ts_packets)) {
            XBOX_LOG_WARN(kTag, "REQUEST_SET_USB_XFER_LEN failed (continuing)");
        }
    }

    // Xbox One tuner uses disable_streaming_master_mode = 1, endpoint 0x82 -> adapt_nr = 0
    uint8_t buf[4]{
        kReqEnableVideo,
        static_cast<uint8_t>(enable ? 0x10 : 0x00),
        static_cast<uint8_t>(enable ? 0x01 : 0x00),
        0x00
    };

    if (!usb_.ControlOut(kVendorOut, kReqEnableVideo, 0, 0, buf, sizeof(buf), 2000)) {
        XBOX_LOG_ERR(kTag, "REQUEST_ENABLE_VIDEO(%d) failed", enable ? 1 : 0);
        return false;
    }
    stream_active_ = enable;
    return true;
}

} // namespace xbox_isdbc
