#include "core/xbox_tuner.h"
#include "core/logger.h"

#include <mmsystem.h>
#include <cwctype>

namespace xbox_isdbc {

namespace {

constexpr const char* kTag = "tuner";

class ScopedTimerPeriod {
public:
    explicit ScopedTimerPeriod(UINT period_ms)
        : period_ms_(period_ms), active_(timeBeginPeriod(period_ms) == TIMERR_NOERROR) {}
    ~ScopedTimerPeriod() {
        if (active_) {
            timeEndPeriod(period_ms_);
        }
    }
    ScopedTimerPeriod(const ScopedTimerPeriod&) = delete;
    ScopedTimerPeriod& operator=(const ScopedTimerPeriod&) = delete;

private:
    UINT period_ms_;
    bool active_;
};

std::wstring ToUpper(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towupper(ch));
    }
    return s;
}

bool ReadAllBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD read_bytes = 0;
    BOOL ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &read_bytes, nullptr);
    CloseHandle(h);
    return ok && read_bytes == out.size();
}

} // namespace

XboxTuner::~XboxTuner() {
    Close();
}

bool XboxTuner::LoadFirmwareFile(const std::vector<std::wstring>& search_dirs,
                                 const std::wstring& filename,
                                 std::vector<uint8_t>& out_bytes) {
    for (const auto& dir : search_dirs) {
        if (dir.empty()) continue;
        std::wstring full = dir;
        if (full.back() != L'\\' && full.back() != L'/') {
            full += L'\\';
        }
        full += filename;
        if (ReadAllBytes(full, out_bytes)) {
            XBOX_LOG_INFO(kTag, "Loaded firmware (%zu bytes)", out_bytes.size());
            return true;
        }
    }
    XBOX_LOG_ERR(kTag, "Firmware file not found in search paths");
    return false;
}

bool XboxTuner::Open(const std::vector<std::wstring>& firmware_search_dirs,
                     const std::wstring& dib0700_fw_name,
                     const std::wstring& mn88472_fw_name,
                     int device_index,
                     const std::wstring& device_path) {
    Close();

    auto devices = EnumerateXboxTunerDevices(false);
    if (devices.empty()) {
        XBOX_LOG_ERR(kTag, "No WinUSB Xbox One Digital TV Tuner (045E:02D5) found");
        return false;
    }

    int selected_idx = -1;
    HANDLE claimed_mutex = nullptr;

    if (!device_path.empty()) {
        std::wstring target = ToUpper(device_path);
        for (size_t i = 0; i < devices.size(); ++i) {
            if (ToUpper(devices[i].interface_path) == target ||
                ToUpper(devices[i].instance_id) == target) {
                if (TryClaimTunerMutex(devices[i].instance_id, &claimed_mutex)) {
                    selected_idx = static_cast<int>(i);
                } else {
                    XBOX_LOG_ERR(kTag, "Specified device is already in use");
                }
                break;
            }
        }
    } else if (device_index >= 0) {
        if (static_cast<size_t>(device_index) < devices.size()) {
            if (TryClaimTunerMutex(devices[static_cast<size_t>(device_index)].instance_id, &claimed_mutex)) {
                selected_idx = device_index;
            } else {
                XBOX_LOG_ERR(kTag, "DeviceIndex=%d is already in use", device_index);
            }
        } else {
            XBOX_LOG_ERR(kTag, "DeviceIndex=%d out of range (found %zu)", device_index, devices.size());
        }
    } else {
        for (size_t i = 0; i < devices.size(); ++i) {
            if (TryClaimTunerMutex(devices[i].instance_id, &claimed_mutex)) {
                selected_idx = static_cast<int>(i);
                break;
            }
        }
        if (selected_idx < 0) {
            XBOX_LOG_ERR(kTag, "All %zu connected tuner(s) are currently in use", devices.size());
        }
    }

    if (selected_idx < 0) {
        return false;
    }

    device_info_ = devices[static_cast<size_t>(selected_idx)];
    device_mutex_ = claimed_mutex;

    usb_ = std::make_unique<UsbDevice>();
    if (!usb_->Open(device_info_.interface_path)) {
        Close();
        return false;
    }

    dib0700_ = std::make_unique<Dib0700>(*usb_);
    if (dib0700_->IsCold()) {
        std::vector<uint8_t> dib_fw;
        if (!LoadFirmwareFile(firmware_search_dirs, dib0700_fw_name, dib_fw)) {
            Close();
            return false;
        }
        if (!dib0700_->DownloadFirmware(dib_fw)) {
            Close();
            return false;
        }
    }

    if (!dib0700_->InitXboxOneGpios()) {
        XBOX_LOG_ERR(kTag, "DiB0700 GPIO initialization failed");
        Close();
        return false;
    }

    mn88472_ = std::make_unique<Mn88472>(*dib0700_);
    if (!mn88472_->Probe()) {
        Close();
        return false;
    }

    std::vector<uint8_t> mn_fw;
    if (!LoadFirmwareFile(firmware_search_dirs, mn88472_fw_name, mn_fw)) {
        Close();
        return false;
    }
    if (!mn88472_->Init(mn_fw)) {
        Close();
        return false;
    }

    tda18250_ = std::make_unique<Tda18250>(*dib0700_);
    if (!tda18250_->Probe()) {
        Close();
        return false;
    }
    if (!tda18250_->Init()) {
        Close();
        return false;
    }

    initialized_ = true;
    XBOX_LOG_INFO(kTag, "Xbox One Digital TV Tuner initialized successfully");
    return true;
}

void XboxTuner::Close() {
    StopStream();

    {
        std::lock_guard<std::mutex> lock(hw_mutex_);
        if (initialized_) {
            if (tda18250_) tda18250_->Sleep();
            if (mn88472_) mn88472_->Sleep();
            initialized_ = false;
        }
        tda18250_.reset();
        mn88472_.reset();
        dib0700_.reset();
        if (usb_) {
            usb_->Close();
            usb_.reset();
        }
    }

    ReleaseTunerClaim(&device_mutex_);
    device_info_ = UsbTunerDeviceInfo{};
}

bool XboxTuner::IsOpen() const {
    return initialized_ && usb_ && usb_->IsOpen();
}

TuneResult XboxTuner::TuneIsdbC(uint32_t freq_hz, uint32_t lock_timeout_ms) {
    TuneResult res{};
    std::lock_guard<std::mutex> lock(hw_mutex_);
    if (!IsOpen()) {
        return res;
    }

    ScopedTimerPeriod timer_period(1);
    XBOX_LOG_INFO(kTag, "Tuning ISDB-C %u Hz (%.3f MHz)", freq_hz, freq_hz / 1000000.0);

    if (!tda18250_->SetParamsIsdbC(freq_hz)) {
        XBOX_LOG_ERR(kTag, "TDA18250 tune failed");
        return res;
    }

    const uint32_t if_hz = tda18250_->GetIfFrequencyHz();
    if (!mn88472_->SetFrontendIsdbC(if_hz)) {
        XBOX_LOG_ERR(kTag, "MN88472 set_frontend failed");
        return res;
    }

    res.success = true;
    const ULONGLONG t0 = GetTickCount64();
    const ULONGLONG deadline = t0 + lock_timeout_ms;

    while (true) {
        DemodStatus st{};
        if (mn88472_->ReadStatusIsdbC(st)) {
            res.status = st;
            if (st.has_lock) {
                res.locked = true;
                res.lock_time_ms = static_cast<uint32_t>(GetTickCount64() - t0);
                XBOX_LOG_INFO(kTag, "Locked in %u ms (CNR=%.1f dB, strength=%u)",
                              res.lock_time_ms, st.cnr_db, st.strength);
                break;
            }
        }
        if (GetTickCount64() >= deadline) {
            res.lock_time_ms = static_cast<uint32_t>(GetTickCount64() - t0);
            XBOX_LOG_WARN(kTag, "Lock timeout after %u ms at %u Hz", res.lock_time_ms, freq_hz);
            break;
        }
        Sleep(20);
    }

    return res;
}

bool XboxTuner::ReadStatus(DemodStatus& out_status) {
    std::lock_guard<std::mutex> lock(hw_mutex_);
    if (!IsOpen()) {
        return false;
    }
    return mn88472_->ReadStatusIsdbC(out_status);
}

bool XboxTuner::StartStream(StreamCallback callback, size_t chunk_size, size_t num_transfers,
                            StreamErrorCallback error_callback) {
    std::lock_guard<std::mutex> lock(hw_mutex_);
    if (!IsOpen()) {
        return false;
    }
    if (usb_->IsStreaming()) {
        return true;
    }

    if (!usb_->StartBulkInStream(Dib0700::kTsBulkInEp, chunk_size, num_transfers,
                                 std::move(callback), std::move(error_callback))) {
        return false;
    }
    if (!dib0700_->SetStreaming(true, 21)) {
        usb_->StopBulkInStream();
        return false;
    }
    return true;
}

void XboxTuner::StopStream() {
    std::lock_guard<std::mutex> lock(hw_mutex_);
    if (usb_) {
        usb_->StopBulkInStream();
    }
    if (dib0700_ && usb_ && usb_->IsOpen()) {
        dib0700_->SetStreaming(false);
    }
}

bool XboxTuner::IsStreaming() const {
    return usb_ && usb_->IsStreaming();
}

} // namespace xbox_isdbc
