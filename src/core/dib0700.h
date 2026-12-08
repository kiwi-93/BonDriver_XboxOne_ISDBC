#pragma once

#include "core/usb_device.h"
#include <cstdint>
#include <mutex>
#include <vector>

namespace xbox_isdbc {

struct I2cMsg {
    uint8_t addr = 0; // 7-bit I2C address
    bool read = false;
    bool no_start = false;
    uint8_t* buf = nullptr;
    uint16_t len = 0;
};

struct Dib0700Hexline {
    uint8_t len = 0;
    uint32_t addr = 0;
    uint8_t type = 0;
    uint8_t data[255]{};
    uint8_t chk = 0;
};

class Dib0700 {
public:
    // DiB0700 USB vendor requests
    static constexpr uint8_t kReqSetUsbXferLen = 0x00;
    static constexpr uint8_t kReqJumpram       = 0x08;
    static constexpr uint8_t kReqSetGpio       = 0x0C;
    static constexpr uint8_t kReqEnableVideo   = 0x0F;
    static constexpr uint8_t kReqSetI2cParam   = 0x10;
    static constexpr uint8_t kReqNewI2cRead    = 0x12;
    static constexpr uint8_t kReqNewI2cWrite   = 0x13;
    static constexpr uint8_t kReqGetVersion    = 0x15;

    // DiB07x0 GPIO numbering (from dib07x0.h)
    static constexpr uint8_t kGpio6  = 8;
    static constexpr uint8_t kGpio10 = 15;
    static constexpr uint8_t kGpioIn  = 0;
    static constexpr uint8_t kGpioOut = 1;

    static constexpr uint8_t kBulkOutEp = 0x01;
    static constexpr uint8_t kTsBulkInEp = 0x82;

    explicit Dib0700(UsbDevice& usb);

    // Parses one binary hexline from dvb-usb-dib0700-1.20.fw.
    // Returns >0 (new offset) on record parsed, 0 on EOF, <0 on malformed data.
    static int ParseNextHexline(const uint8_t* fw_data, size_t fw_size, size_t offset, Dib0700Hexline& out_hx);

    bool GetVersion(uint32_t* hw_version = nullptr, uint32_t* rom_version = nullptr,
                    uint32_t* fw_version = nullptr, uint32_t* fw_type = nullptr);
    bool IsCold();
    bool DownloadFirmware(const std::vector<uint8_t>& fw_bytes);

    bool SetGpio(uint8_t gpio, uint8_t dir, uint8_t val);
    bool InitXboxOneGpios();

    bool I2cTransfer(I2cMsg* msgs, size_t num_msgs);
    bool SetStreaming(bool enable, uint16_t nb_ts_packets = 21);

    uint32_t FirmwareVersion() const { return fw_version_; }

private:
    bool JumpRam(uint32_t address);
    bool SetUsbXferLen(uint16_t nb_ts_packets);

    UsbDevice& usb_;
    std::mutex i2c_mutex_;
    uint32_t fw_version_ = 0;
    bool stream_active_ = false;
};

} // namespace xbox_isdbc
