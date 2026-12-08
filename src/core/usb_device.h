#pragma once

#include <windows.h>
#include <winusb.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xbox_isdbc {

inline constexpr uint16_t kXboxTunerVid = 0x045E;
inline constexpr uint16_t kXboxTunerPid = 0x02D5;

// {9A7E4B21-6C3D-4F18-B2A5-8E1D3F6C9042}
inline constexpr GUID kXboxTunerInterfaceGuid = {
    0x9a7e4b21, 0x6c3d, 0x4f18, {0xb2, 0xa5, 0x8e, 0x1d, 0x3f, 0x6c, 0x90, 0x42}
};

struct UsbTunerDeviceInfo {
    std::wstring instance_id;
    std::wstring interface_path;
    std::wstring device_desc;
    std::wstring service_name;
    bool is_winusb = false;
};

// Enumerates connected Xbox One Digital TV Tuner devices (VID_045E&PID_02D5).
std::vector<UsbTunerDeviceInfo> EnumerateXboxTunerDevices(bool include_non_winusb = false);

// Exclusive-instance claim helpers for multi-tuner coordination across BonDriver instances/threads/processes.
std::wstring MakeTunerMutexName(const std::wstring& instance_id);
bool TryClaimTunerMutex(const std::wstring& instance_id, HANDLE* out_mutex);
void ReleaseTunerClaim(HANDLE* claim_handle);
bool IsTunerInUse(const std::wstring& instance_id);
uint32_t CountActiveTuners();

// Enforces strict FIFO delivery order for asynchronous/synchronous USB bulk IN transfers.
class OrderedTransferQueue {
public:
    enum class SlotState {
        Free = 0,
        Pending = 1,
        Completed = 2,
    };

    explicit OrderedTransferQueue(size_t num_slots);

    void OnSubmittedPending(size_t slot);
    void OnCompletedSync(size_t slot, size_t bytes);
    void OnAsyncCompleted(size_t slot, size_t bytes, uint32_t error_code);

    bool HasReadyHead() const;
    bool PopReadyHead(size_t& out_slot, size_t& out_bytes, uint32_t& out_error);

    bool Empty() const { return inflight_.empty(); }
    size_t InflightCount() const { return inflight_.size(); }
    size_t PeekHeadSlot() const { return inflight_.front(); }
    bool IsPending(size_t slot) const;

private:
    struct SlotInfo {
        SlotState state = SlotState::Free;
        size_t bytes = 0;
        uint32_t error_code = 0;
    };

    std::vector<SlotInfo> slots_;
    std::deque<size_t> inflight_;
};

// Shared thread-safe startup handshake between caller and asynchronous USB reader thread.
struct StartupSignal {
    std::mutex mtx;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;

    void Notify(bool success) {
        std::lock_guard<std::mutex> lock(mtx);
        ok = success;
        done = true;
        cv.notify_all();
    }

    bool Wait() {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [this]() { return done; });
        return ok;
    }
};

class UsbDevice {
public:
    using StreamCallback = std::function<void(const uint8_t* data, size_t size)>;
    using StreamErrorCallback = std::function<void(uint32_t error_code)>;

    UsbDevice() = default;
    ~UsbDevice();

    UsbDevice(const UsbDevice&) = delete;
    UsbDevice& operator=(const UsbDevice&) = delete;

    bool Open(const std::wstring& interface_path);
    void Close();
    bool IsOpen() const;

    // Synchronous USB control transfers (serialized internally).
    bool ControlIn(uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                   uint8_t* buffer, uint16_t length, int* out_actual_len = nullptr,
                   uint32_t timeout_ms = 2000);
    bool ControlOut(uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                    const uint8_t* buffer, uint16_t length, uint32_t timeout_ms = 2000);

    // Synchronous Bulk OUT transfer (e.g. EP 0x01 for DiB0700 firmware download).
    bool BulkOut(uint8_t pipe_id, const uint8_t* data, size_t length,
                 size_t* out_transferred = nullptr, uint32_t timeout_ms = 2000);

    // Asynchronous Bulk IN streaming (e.g. EP 0x82 for MPEG-2 TS).
    bool StartBulkInStream(uint8_t pipe_id, size_t chunk_size, size_t num_transfers,
                           StreamCallback callback,
                           StreamErrorCallback error_callback = nullptr);
    void StopBulkInStream();
    bool IsStreaming() const;
    bool HasStreamError() const { return stream_failed_.load(); }

private:
    bool WaitOverlapped(OVERLAPPED& ov, DWORD* transferred, uint32_t timeout_ms, uint8_t abort_pipe_id = 0);
    void ReaderLoop(uint8_t pipe_id, size_t chunk_size, size_t num_transfers,
                    std::shared_ptr<StartupSignal> startup);

    HANDLE dev_handle_ = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE winusb_handle_ = nullptr;

    mutable std::mutex io_mutex_;

    std::atomic<bool> streaming_{false};
    std::atomic<bool> stream_failed_{false};
    uint8_t stream_pipe_id_ = 0x82;
    HANDLE stop_event_ = nullptr;
    std::thread reader_thread_;
    StreamCallback stream_callback_;
    StreamErrorCallback stream_error_callback_;
};

} // namespace xbox_isdbc