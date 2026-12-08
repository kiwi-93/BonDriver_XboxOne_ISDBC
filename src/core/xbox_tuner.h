#pragma once

#include "core/dib0700.h"
#include "core/mn88472.h"
#include "core/tda18250.h"
#include "core/usb_device.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace xbox_isdbc {

struct TuneResult {
    bool success = false;
    bool locked = false;
    uint32_t lock_time_ms = 0;
    DemodStatus status{};
};

class XboxTuner {
public:
    using StreamCallback = UsbDevice::StreamCallback;
    using StreamErrorCallback = UsbDevice::StreamErrorCallback;

    XboxTuner() = default;
    ~XboxTuner();

    XboxTuner(const XboxTuner&) = delete;
    XboxTuner& operator=(const XboxTuner&) = delete;

    // Opens a tuner matching device_path (if non-empty), device_index (>= 0), or
    // first free tuner via named mutex (when device_index < 0).
    bool Open(const std::vector<std::wstring>& firmware_search_dirs,
              const std::wstring& dib0700_fw_name,
              const std::wstring& mn88472_fw_name,
              int device_index = -1,
              const std::wstring& device_path = {});

    void Close();
    bool IsOpen() const;

    TuneResult TuneIsdbC(uint32_t freq_hz, uint32_t lock_timeout_ms = 1500);
    bool ReadStatus(DemodStatus& out_status);

    bool StartStream(StreamCallback callback, size_t chunk_size = 32768, size_t num_transfers = 16,
                     StreamErrorCallback error_callback = nullptr);
    void StopStream();
    bool IsStreaming() const;
    bool HasStreamError() const { return usb_ && usb_->HasStreamError(); }

    const UsbTunerDeviceInfo& DeviceInfo() const { return device_info_; }

private:
    static bool LoadFirmwareFile(const std::vector<std::wstring>& search_dirs,
                                 const std::wstring& filename,
                                 std::vector<uint8_t>& out_bytes);

    UsbTunerDeviceInfo device_info_{};
    HANDLE device_mutex_ = nullptr;
    std::unique_ptr<UsbDevice> usb_;
    std::unique_ptr<Dib0700> dib0700_;
    std::unique_ptr<Mn88472> mn88472_;
    std::unique_ptr<Tda18250> tda18250_;

    mutable std::mutex hw_mutex_;
    bool initialized_ = false;
};

} // namespace xbox_isdbc
