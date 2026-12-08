#include "core/usb_device.h"
#include "core/logger.h"

#include <setupapi.h>
#include <devguid.h>
#include <objbase.h>
#include <algorithm>
#include <condition_variable>
#include <cwctype>
#include <cstring>

namespace xbox_isdbc {

namespace {

constexpr const char* kTag = "usb";

std::wstring ToUpper(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towupper(ch));
    }
    return s;
}

bool ContainsCaseInsensitive(const std::wstring& haystack, const std::wstring& needle) {
    return ToUpper(haystack).find(ToUpper(needle)) != std::wstring::npos;
}

std::wstring ReadDeviceRegistryStringProperty(HDEVINFO dev_info, SP_DEVINFO_DATA& dev_data, DWORD prop) {
    DWORD type = 0;
    DWORD needed = 0;
    SetupDiGetDeviceRegistryPropertyW(dev_info, &dev_data, prop, &type, nullptr, 0, &needed);
    if (needed == 0) {
        return {};
    }
    std::vector<wchar_t> buf((needed / sizeof(wchar_t)) + 2, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(
            dev_info, &dev_data, prop, &type,
            reinterpret_cast<PBYTE>(buf.data()),
            static_cast<DWORD>(buf.size() * sizeof(wchar_t)), nullptr)) {
        return {};
    }
    return std::wstring(buf.data());
}

bool MultiSzContainsVidPid(HDEVINFO dev_info, SP_DEVINFO_DATA& dev_data) {
    DWORD type = 0;
    DWORD needed = 0;
    SetupDiGetDeviceRegistryPropertyW(dev_info, &dev_data, SPDRP_HARDWAREID, &type, nullptr, 0, &needed);
    if (needed == 0) {
        return false;
    }
    std::vector<wchar_t> buf((needed / sizeof(wchar_t)) + 2, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(
            dev_info, &dev_data, SPDRP_HARDWAREID, &type,
            reinterpret_cast<PBYTE>(buf.data()),
            static_cast<DWORD>(buf.size() * sizeof(wchar_t)), nullptr)) {
        return false;
    }

    const wchar_t* p = buf.data();
    while (*p) {
        std::wstring entry(p);
        if (ContainsCaseInsensitive(entry, L"VID_045E&PID_02D5")) {
            return true;
        }
        p += entry.size() + 1;
        if (type != REG_MULTI_SZ) {
            break;
        }
    }
    return false;
}

std::vector<GUID> ReadDeviceInterfaceGuids(HDEVINFO dev_info, SP_DEVINFO_DATA& dev_data) {
    std::vector<GUID> guids;
    HKEY hkey = SetupDiOpenDevRegKey(dev_info, &dev_data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (hkey != INVALID_HANDLE_VALUE) {
        auto try_read = [&](const wchar_t* value_name) {
            DWORD type = 0;
            DWORD bytes = 0;
            if (RegQueryValueExW(hkey, value_name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) {
                return;
            }
            std::vector<wchar_t> buf((bytes / sizeof(wchar_t)) + 2, L'\0');
            if (RegQueryValueExW(hkey, value_name, nullptr, &type,
                                 reinterpret_cast<LPBYTE>(buf.data()), &bytes) != ERROR_SUCCESS) {
                return;
            }
            const wchar_t* p = buf.data();
            while (*p) {
                std::wstring str(p);
                GUID g{};
                if (CLSIDFromString(str.c_str(), &g) == NOERROR) {
                    guids.push_back(g);
                }
                p += str.size() + 1;
                if (type != REG_MULTI_SZ) {
                    break;
                }
            }
        };

        try_read(L"DeviceInterfaceGUIDs");
        try_read(L"DeviceInterfaceGUID");
        RegCloseKey(hkey);
    }

    // Always try our fixed INF GUID as fallback
    guids.push_back(kXboxTunerInterfaceGuid);
    return guids;
}

std::wstring ResolveInterfacePath(const std::wstring& target_instance_id, const std::vector<GUID>& guids) {
    std::wstring target_upper = ToUpper(target_instance_id);
    for (const GUID& guid : guids) {
        HDEVINFO if_set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (if_set == INVALID_HANDLE_VALUE) {
            continue;
        }

        SP_DEVICE_INTERFACE_DATA if_data{};
        if_data.cbSize = sizeof(if_data);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(if_set, nullptr, &guid, idx, &if_data); ++idx) {
            DWORD detail_bytes = 0;
            SetupDiGetDeviceInterfaceDetailW(if_set, &if_data, nullptr, 0, &detail_bytes, nullptr);
            if (detail_bytes == 0) {
                continue;
            }
            std::vector<uint8_t> detail_buf(detail_bytes);
            auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detail_buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

            SP_DEVINFO_DATA dev_data{};
            dev_data.cbSize = sizeof(dev_data);
            if (!SetupDiGetDeviceInterfaceDetailW(if_set, &if_data, detail, detail_bytes, nullptr, &dev_data)) {
                continue;
            }

            wchar_t inst_buf[512]{};
            if (!SetupDiGetDeviceInstanceIdW(if_set, &dev_data, inst_buf, 512, nullptr)) {
                continue;
            }
            if (ToUpper(inst_buf) == target_upper) {
                std::wstring result(detail->DevicePath);
                SetupDiDestroyDeviceInfoList(if_set);
                return result;
            }
        }
        SetupDiDestroyDeviceInfoList(if_set);
    }
    return {};
}

uint64_t Fnv1a64(const std::wstring& s) {
    uint64_t h = 14695981039346656037ULL;
    for (wchar_t ch : s) {
        uint16_t u = static_cast<uint16_t>(std::towupper(ch));
        h ^= (u & 0xFF);
        h *= 1099511628211ULL;
        h ^= ((u >> 8) & 0xFF);
        h *= 1099511628211ULL;
    }
    return h;
}

bool IsFatalUsbError(DWORD err) {
    return err == ERROR_DEVICE_NOT_CONNECTED ||
           err == ERROR_GEN_FAILURE ||
           err == ERROR_NO_SUCH_DEVICE ||
           err == ERROR_BAD_COMMAND ||
           err == ERROR_FILE_NOT_FOUND ||
           err == ERROR_INVALID_HANDLE;
}

} // namespace

OrderedTransferQueue::OrderedTransferQueue(size_t num_slots)
    : slots_(num_slots) {
}

void OrderedTransferQueue::OnSubmittedPending(size_t slot) {
    if (slot >= slots_.size()) return;
    slots_[slot].state = SlotState::Pending;
    slots_[slot].bytes = 0;
    slots_[slot].error_code = 0;
    inflight_.push_back(slot);
}

void OrderedTransferQueue::OnCompletedSync(size_t slot, size_t bytes) {
    if (slot >= slots_.size()) return;
    slots_[slot].state = SlotState::Completed;
    slots_[slot].bytes = bytes;
    slots_[slot].error_code = 0;
    inflight_.push_back(slot);
}

void OrderedTransferQueue::OnAsyncCompleted(size_t slot, size_t bytes, uint32_t error_code) {
    if (slot >= slots_.size()) return;
    slots_[slot].state = SlotState::Completed;
    slots_[slot].bytes = bytes;
    slots_[slot].error_code = error_code;
}

bool OrderedTransferQueue::HasReadyHead() const {
    if (inflight_.empty()) {
        return false;
    }
    return slots_[inflight_.front()].state == SlotState::Completed;
}

bool OrderedTransferQueue::PopReadyHead(size_t& out_slot, size_t& out_bytes, uint32_t& out_error) {
    if (!HasReadyHead()) {
        return false;
    }
    out_slot = inflight_.front();
    out_bytes = slots_[out_slot].bytes;
    out_error = slots_[out_slot].error_code;
    slots_[out_slot] = SlotInfo{};
    inflight_.pop_front();
    return true;
}

bool OrderedTransferQueue::IsPending(size_t slot) const {
    return slot < slots_.size() && slots_[slot].state == SlotState::Pending;
}

std::vector<UsbTunerDeviceInfo> EnumerateXboxTunerDevices(bool include_non_winusb) {
    std::vector<UsbTunerDeviceInfo> devices;

    HDEVINFO dev_set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (dev_set == INVALID_HANDLE_VALUE) {
        return devices;
    }

    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(dev_data);

    for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_set, idx, &dev_data); ++idx) {
        wchar_t inst_buf[512]{};
        if (!SetupDiGetDeviceInstanceIdW(dev_set, &dev_data, inst_buf, 512, nullptr)) {
            continue;
        }
        std::wstring instance_id(inst_buf);

        if (!ContainsCaseInsensitive(instance_id, L"VID_045E&PID_02D5") &&
            !MultiSzContainsVidPid(dev_set, dev_data)) {
            continue;
        }

        std::wstring service = ReadDeviceRegistryStringProperty(dev_set, dev_data, SPDRP_SERVICE);
        std::wstring desc = ReadDeviceRegistryStringProperty(dev_set, dev_data, SPDRP_DEVICEDESC);
        bool is_winusb = (_wcsicmp(service.c_str(), L"WinUSB") == 0);

        if (!is_winusb && !include_non_winusb) {
            continue;
        }

        std::wstring if_path;
        if (is_winusb) {
            auto guids = ReadDeviceInterfaceGuids(dev_set, dev_data);
            if_path = ResolveInterfacePath(instance_id, guids);
            if (if_path.empty() && !include_non_winusb) {
                continue;
            }
        }

        UsbTunerDeviceInfo info;
        info.instance_id = std::move(instance_id);
        info.interface_path = std::move(if_path);
        info.device_desc = std::move(desc);
        info.service_name = std::move(service);
        info.is_winusb = is_winusb;
        devices.push_back(std::move(info));
    }

    SetupDiDestroyDeviceInfoList(dev_set);

    std::sort(devices.begin(), devices.end(), [](const UsbTunerDeviceInfo& a, const UsbTunerDeviceInfo& b) {
        return ToUpper(a.instance_id) < ToUpper(b.instance_id);
    });

    return devices;
}

std::wstring MakeTunerMutexName(const std::wstring& instance_id) {
    uint64_t hash = Fnv1a64(instance_id);
    wchar_t buf[80];
    swprintf_s(buf, L"\\\\.\\pipe\\XboxOneISDBC_Lock_%016llX", static_cast<unsigned long long>(hash));
    return std::wstring(buf);
}

bool TryClaimTunerMutex(const std::wstring& instance_id, HANDLE* out_mutex) {
    if (!out_mutex) {
        return false;
    }
    *out_mutex = nullptr;
    std::wstring name = MakeTunerMutexName(instance_id);
    HANDLE h = CreateNamedPipeW(
        name.c_str(),
        PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_NOWAIT,
        1,
        0,
        0,
        0,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    *out_mutex = h;
    return true;
}

void ReleaseTunerClaim(HANDLE* claim_handle) {
    if (claim_handle && *claim_handle && *claim_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(*claim_handle);
        *claim_handle = nullptr;
    }
}

bool IsTunerInUse(const std::wstring& instance_id) {
    std::wstring name = MakeTunerMutexName(instance_id);
    if (WaitNamedPipeW(name.c_str(), 0)) {
        return true;
    }
    DWORD err = GetLastError();
    return err != ERROR_FILE_NOT_FOUND;
}

uint32_t CountActiveTuners() {
    uint32_t count = 0;
    auto devs = EnumerateXboxTunerDevices(false);
    for (const auto& d : devs) {
        if (IsTunerInUse(d.instance_id)) {
            ++count;
        }
    }
    return count;
}

UsbDevice::~UsbDevice() {
    Close();
}

bool UsbDevice::Open(const std::wstring& interface_path) {
    Close();

    HANDLE h = CreateFileW(
        interface_path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        XBOX_LOG_ERR(kTag, "CreateFileW failed (err=%lu)", GetLastError());
        return false;
    }

    WINUSB_INTERFACE_HANDLE wusb = nullptr;
    if (!WinUsb_Initialize(h, &wusb)) {
        XBOX_LOG_ERR(kTag, "WinUsb_Initialize failed (err=%lu)", GetLastError());
        CloseHandle(h);
        return false;
    }

    dev_handle_ = h;
    winusb_handle_ = wusb;
    return true;
}

void UsbDevice::Close() {
    StopBulkInStream();
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (winusb_handle_) {
        WinUsb_Free(winusb_handle_);
        winusb_handle_ = nullptr;
    }
    if (dev_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(dev_handle_);
        dev_handle_ = INVALID_HANDLE_VALUE;
    }
}

bool UsbDevice::IsOpen() const {
    return winusb_handle_ != nullptr;
}

bool UsbDevice::WaitOverlapped(OVERLAPPED& ov, DWORD* transferred, uint32_t timeout_ms, uint8_t abort_pipe_id) {
    DWORD w = WaitForSingleObject(ov.hEvent, timeout_ms);
    if (w != WAIT_OBJECT_0) {
        if (abort_pipe_id != 0) {
            WinUsb_AbortPipe(winusb_handle_, abort_pipe_id);
        } else {
            CancelIoEx(dev_handle_, &ov);
        }
        DWORD dummy = 0;
        WinUsb_GetOverlappedResult(winusb_handle_, &ov, &dummy, TRUE);
        return false;
    }
    if (!WinUsb_GetOverlappedResult(winusb_handle_, &ov, transferred, FALSE)) {
        return false;
    }
    return true;
}

bool UsbDevice::ControlIn(uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                          uint8_t* buffer, uint16_t length, int* out_actual_len,
                          uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!winusb_handle_) {
        return false;
    }

    WINUSB_SETUP_PACKET setup{};
    setup.RequestType = static_cast<UCHAR>(request_type | 0x80); // Device-to-host
    setup.Request = request;
    setup.Value = value;
    setup.Index = index;
    setup.Length = length;

    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) {
        return false;
    }

    ULONG transferred = 0;
    BOOL ok = WinUsb_ControlTransfer(winusb_handle_, setup, buffer, length, &transferred, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_DBG(kTag, "ControlIn req=0x%02X err=%lu", request, err);
            return false;
        }
        DWORD ov_bytes = 0;
        if (!WaitOverlapped(ov, &ov_bytes, timeout_ms)) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_DBG(kTag, "ControlIn req=0x%02X timeout/fail", request);
            return false;
        }
        transferred = ov_bytes;
    }

    CloseHandle(ov.hEvent);
    if (out_actual_len) {
        *out_actual_len = static_cast<int>(transferred);
    }
    return true;
}

bool UsbDevice::ControlOut(uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                           const uint8_t* buffer, uint16_t length, uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!winusb_handle_) {
        return false;
    }

    WINUSB_SETUP_PACKET setup{};
    setup.RequestType = static_cast<UCHAR>(request_type & ~0x80); // Host-to-device
    setup.Request = request;
    setup.Value = value;
    setup.Index = index;
    setup.Length = length;

    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) {
        return false;
    }

    ULONG transferred = 0;
    BOOL ok = WinUsb_ControlTransfer(
        winusb_handle_, setup,
        const_cast<PUCHAR>(buffer), length, &transferred, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_DBG(kTag, "ControlOut req=0x%02X err=%lu", request, err);
            return false;
        }
        DWORD ov_bytes = 0;
        if (!WaitOverlapped(ov, &ov_bytes, timeout_ms)) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_DBG(kTag, "ControlOut req=0x%02X timeout/fail", request);
            return false;
        }
        transferred = ov_bytes;
    }

    CloseHandle(ov.hEvent);
    return transferred == length;
}

bool UsbDevice::BulkOut(uint8_t pipe_id, const uint8_t* data, size_t length,
                        size_t* out_transferred, uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!winusb_handle_) {
        return false;
    }

    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) {
        return false;
    }

    ULONG transferred = 0;
    BOOL ok = WinUsb_WritePipe(
        winusb_handle_, pipe_id,
        const_cast<PUCHAR>(data), static_cast<ULONG>(length),
        &transferred, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_ERR(kTag, "BulkOut pipe=0x%02X err=%lu", pipe_id, err);
            return false;
        }
        DWORD ov_bytes = 0;
        if (!WaitOverlapped(ov, &ov_bytes, timeout_ms, pipe_id)) {
            CloseHandle(ov.hEvent);
            XBOX_LOG_ERR(kTag, "BulkOut pipe=0x%02X timeout/fail", pipe_id);
            return false;
        }
        transferred = ov_bytes;
    }

    CloseHandle(ov.hEvent);
    if (out_transferred) {
        *out_transferred = static_cast<size_t>(transferred);
    }
    return transferred == length;
}

bool UsbDevice::StartBulkInStream(uint8_t pipe_id, size_t chunk_size, size_t num_transfers,
                                  StreamCallback callback,
                                  StreamErrorCallback error_callback) {
    StopBulkInStream();
    if (!winusb_handle_ || !callback || chunk_size == 0 || num_transfers == 0) {
        return false;
    }

    if (num_transfers > 32) {
        num_transfers = 32;
    }
    // Ensure multiple of 512 bytes for WinUSB RAW_IO.
    chunk_size = ((chunk_size + 511) / 512) * 512;

    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!winusb_handle_) {
            return false;
        }
        UCHAR enable = 1;
        WinUsb_ResetPipe(winusb_handle_, pipe_id);
        WinUsb_SetPipePolicy(winusb_handle_, pipe_id, AUTO_CLEAR_STALL, sizeof(enable), &enable);
        WinUsb_SetPipePolicy(winusb_handle_, pipe_id, RAW_IO, sizeof(enable), &enable);
        WinUsb_SetPipePolicy(winusb_handle_, pipe_id, RESET_PIPE_ON_RESUME, sizeof(enable), &enable);
    }

    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) {
        return false;
    }

    stream_pipe_id_ = pipe_id;
    stream_callback_ = std::move(callback);
    stream_error_callback_ = std::move(error_callback);
    stream_failed_.store(false);
    streaming_.store(true);

    auto startup = std::make_shared<StartupSignal>();
    reader_thread_ = std::thread(&UsbDevice::ReaderLoop, this, pipe_id, chunk_size, num_transfers, startup);
    SetThreadPriority(reader_thread_.native_handle(), THREAD_PRIORITY_ABOVE_NORMAL);

    const bool ok = startup->Wait();
    if (!ok) {
        StopBulkInStream();
        return false;
    }

    return true;
}

void UsbDevice::StopBulkInStream() {
    streaming_.store(false);
    if (stop_event_) {
        SetEvent(stop_event_);
    }
    if (winusb_handle_ && reader_thread_.joinable()) {
        WinUsb_AbortPipe(winusb_handle_, stream_pipe_id_);
    }
    if (reader_thread_.joinable()) {
        reader_thread_.join();
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    stream_callback_ = nullptr;
    stream_error_callback_ = nullptr;
}

bool UsbDevice::IsStreaming() const {
    return streaming_.load();
}

void UsbDevice::ReaderLoop(uint8_t pipe_id, size_t chunk_size, size_t num_transfers,
                           std::shared_ptr<StartupSignal> startup) {
    struct Transfer {
        OVERLAPPED ov{};
        std::vector<uint8_t> buf;
    };

    std::vector<Transfer> xfers(num_transfers);
    bool events_ok = true;
    for (auto& x : xfers) {
        x.buf.resize(chunk_size);
        x.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!x.ov.hEvent) {
            events_ok = false;
            break;
        }
    }

    auto notify_startup = [&](bool ok) {
        if (startup) {
            startup->Notify(ok);
        }
    };

    if (!events_ok) {
        for (auto& x : xfers) {
            if (x.ov.hEvent) CloseHandle(x.ov.hEvent);
        }
        notify_startup(false);
        return;
    }

    OrderedTransferQueue queue(num_transfers);
    auto submit = [&](size_t idx, DWORD* out_err) -> bool {
        ResetEvent(xfers[idx].ov.hEvent);
        ULONG read_bytes = 0;
        BOOL ok = WinUsb_ReadPipe(
            winusb_handle_, pipe_id,
            xfers[idx].buf.data(), static_cast<ULONG>(xfers[idx].buf.size()),
            &read_bytes, &xfers[idx].ov);
        if (ok) {
            queue.OnCompletedSync(idx, static_cast<size_t>(read_bytes));
            return true;
        }
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            queue.OnSubmittedPending(idx);
            return true;
        }
        if (out_err) *out_err = err;
        XBOX_LOG_ERR(kTag, "WinUsb_ReadPipe submit failed (slot=%zu, err=%lu)", idx, err);
        return false;
    };

    // Initial prime in strict order 0..num_transfers-1
    for (size_t i = 0; i < num_transfers; ++i) {
        if (!streaming_.load()) {
            break;
        }
        DWORD prime_err = 0;
        if (!submit(i, &prime_err)) {
            if (IsFatalUsbError(prime_err)) {
                break;
            }
        }
    }

    const bool startup_ok = streaming_.load() && (queue.InflightCount() > 0);
    notify_startup(startup_ok);
    if (!startup_ok) {
        WinUsb_AbortPipe(winusb_handle_, pipe_id);
        for (size_t i = 0; i < num_transfers; ++i) {
            if (queue.IsPending(i)) {
                DWORD bytes = 0;
                WinUsb_GetOverlappedResult(winusb_handle_, &xfers[i].ov, &bytes, TRUE);
            }
            if (xfers[i].ov.hEvent) {
                CloseHandle(xfers[i].ov.hEvent);
            }
        }
        return;
    }

    StreamCallback data_cb = stream_callback_;
    StreamErrorCallback err_cb = stream_error_callback_;
    DWORD fatal_err = 0;
    size_t consecutive_errors = 0;

    while (streaming_.load()) {
        while (streaming_.load() && queue.HasReadyHead()) {
            size_t slot = 0;
            size_t bytes = 0;
            uint32_t err = 0;
            if (!queue.PopReadyHead(slot, bytes, err)) {
                break;
            }

            if (err == 0) {
                consecutive_errors = 0;
                if (bytes > 0 && data_cb) {
                    data_cb(xfers[slot].buf.data(), bytes);
                }
            } else {
                ++consecutive_errors;
                if (err != ERROR_OPERATION_ABORTED && streaming_.load()) {
                    XBOX_LOG_WARN(kTag, "WinUsb_GetOverlappedResult err=%lu", err);
                }
                if (IsFatalUsbError(err) || consecutive_errors >= num_transfers * 2) {
                    fatal_err = err;
                    break;
                }
            }

            if (!streaming_.load()) {
                break;
            }

            DWORD sub_err = 0;
            if (!submit(slot, &sub_err)) {
                ++consecutive_errors;
                if (IsFatalUsbError(sub_err) || queue.Empty() || consecutive_errors >= num_transfers * 2) {
                    fatal_err = (sub_err != 0) ? sub_err : ERROR_GEN_FAILURE;
                    break;
                }
                Sleep(5);
            }
        }

        if (!streaming_.load() || fatal_err != 0 || queue.Empty()) {
            if (fatal_err == 0 && streaming_.load() && queue.Empty()) {
                fatal_err = ERROR_GEN_FAILURE;
            }
            break;
        }

        size_t head = queue.PeekHeadSlot();
        HANDLE handles[2] = { stop_event_, xfers[head].ov.hEvent };
        DWORD w = WaitForMultipleObjects(2, handles, FALSE, 500);
        if (!streaming_.load() || w == WAIT_OBJECT_0) {
            break;
        }
        if (w == WAIT_TIMEOUT) {
            continue;
        }
        if (w == WAIT_OBJECT_0 + 1) {
            DWORD bytes = 0;
            BOOL ok = WinUsb_GetOverlappedResult(winusb_handle_, &xfers[head].ov, &bytes, FALSE);
            DWORD err = ok ? 0 : GetLastError();
            if (!ok && err == ERROR_IO_INCOMPLETE) {
                continue;
            }
            queue.OnAsyncCompleted(head, ok ? static_cast<size_t>(bytes) : 0, err);
        } else {
            fatal_err = GetLastError();
            if (fatal_err == 0) {
                fatal_err = ERROR_GEN_FAILURE;
            }
            break;
        }
    }

    // Drain any in-flight overlapped transfers cleanly before freeing buffers
    WinUsb_AbortPipe(winusb_handle_, pipe_id);
    for (size_t i = 0; i < num_transfers; ++i) {
        if (queue.IsPending(i)) {
            DWORD bytes = 0;
            WinUsb_GetOverlappedResult(winusb_handle_, &xfers[i].ov, &bytes, TRUE);
        }
        if (xfers[i].ov.hEvent) {
            CloseHandle(xfers[i].ov.hEvent);
        }
    }

    if (fatal_err != 0 && streaming_.exchange(false)) {
        stream_failed_.store(true);
        XBOX_LOG_ERR(kTag, "Bulk IN stream terminated with error=%lu", fatal_err);
        if (err_cb) {
            err_cb(fatal_err);
        }
    }
}

} // namespace xbox_isdbc