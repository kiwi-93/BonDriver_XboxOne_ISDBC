#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

namespace xbox_isdbc {

enum class TsmfMode {
    Off = 0,
    Tsid = 1,
    Relative = 2,
    Tlv = 3,
};

struct TsmfStreamInfo {
    uint8_t stream_status = 0;       // 1 = active
    uint16_t stream_id = 0;          // TSID
    uint16_t original_network_id = 0;
    uint8_t receive_status = 0;
    uint8_t ts_type = 1;             // 1 = MPEG-2 TS, 0 = Split TLV (when frame_type == 2)
};

struct TsmfHeader {
    uint8_t continuity_counter = 0;
    uint16_t frame_sync = 0;
    uint8_t version_number = 0;
    uint8_t relative_stream_number_mode = 0;
    uint8_t frame_type = 0;
    uint8_t emergency_indicator = 0;
    std::array<TsmfStreamInfo, 15> stream_info{};
    std::array<uint8_t, 52> relative_stream_number{};
};

class TsmfParser {
public:
    static constexpr size_t kTsPacketSize = 188;
    static constexpr uint8_t kTsSyncByte = 0x47;
    static constexpr uint16_t kTsmfPid = 0x002F;
    static constexpr uint16_t kSplitTlvPid = 0x002D;
    static constexpr uint8_t kTlvSyncByte = 0x7F;
    static constexpr uint16_t kFrameSyncNormal = 0x1A86;
    static constexpr uint16_t kFrameSyncInverted = 0x0579;

    TsmfParser() = default;

    using HeaderCallback = std::function<void(const TsmfHeader&)>;

    static uint32_t Mpeg2Crc32(const uint8_t* data, size_t len);
    static bool ParseTsmfHeader(const uint8_t* packet188, size_t len, TsmfHeader& out_header);

    void SetHeaderCallback(HeaderCallback cb);
    void Configure(TsmfMode mode, uint16_t tsid, uint16_t onid, uint8_t relative_ts_num,
                   bool delete_null_packets);
    void Reset();

    // Processes an arbitrary chunk of USB TS bytes, synchronizing on 188-byte TS packets
    // and appending filtered TS packets or reassembled raw 0x7F ARIB MMT/TLV packets to out_packets.
    void Process(const uint8_t* data, size_t len, std::vector<uint8_t>& out_packets);

    bool HasValidHeader() const;
    TsmfHeader GetLastHeader() const;
    bool IsOutputtingTlv() const { return outputting_tlv_.load(); }
    uint64_t HeaderCount() const { return header_count_.load(); }

private:
    bool SyncPacket(const uint8_t* buf, size_t len, size_t& out_truncate);
    void ProcessTsPacket(const uint8_t* pkt, TsmfMode mode,
                         uint16_t tsid, uint16_t onid, uint8_t rel_ts, bool del_null,
                         std::vector<uint8_t>& out_packets);
    void ProcessSplitTlvUnit(const uint8_t* pkt, bool del_null, std::vector<uint8_t>& out_packets);
    void FlushTlvPackets(bool del_null, std::vector<uint8_t>& out_packets);
    static bool IsValidTlvPacketType(uint8_t pkt_type);

    mutable std::mutex mutex_;
    TsmfMode mode_ = TsmfMode::Off;
    uint16_t target_tsid_ = 0xFFFF;
    uint16_t target_onid_ = 0xFFFF;
    uint8_t target_rel_ts_ = 0; // 1..15 when mode_ == Relative
    bool delete_null_packets_ = false;
    bool reset_pending_ = false;
    std::atomic<bool> outputting_tlv_{false};
    std::atomic<uint64_t> header_count_{0};
    HeaderCallback header_cb_;

    // Processing state (owned by streaming thread / single caller)
    std::vector<uint8_t> leftover_;
    std::vector<uint8_t> tlv_buf_;
    bool ts_synced_ = false;
    bool tlv_synced_ = false;
    bool has_last_tsmf_cc_ = false;
    uint8_t last_tsmf_cc_ = 0;
    int slot_counter_ = -1;
    bool has_header_ = false;
    TsmfHeader last_header_{};
};

enum class StreamWaitResult {
    Ready = 0,
    Timeout = 1,
    Error = 2,
};

// Synchronizes TsmfParser configuration switches with queued output packets using a
// monotonic channel generation counter so stale packets from an old channel cannot leak across switches.
class ChannelStreamPipeline {
public:
    explicit ChannelStreamPipeline(size_t max_queue_bytes = 4 * 1024 * 1024);

    void SetMaxQueueBytes(size_t max_bytes);
    void SetActive(bool active);
    void SwitchAndPurge(TsmfMode mode, uint16_t tsid, uint16_t onid, uint8_t rel_ts,
                        bool delete_null_packets);
    void Purge();
    void ProcessAndEnqueue(const uint8_t* data, size_t size);
    void NotifyStreamError();

    bool HasStreamError() const;
    size_t ReadyCount() const;
    StreamWaitResult Wait(uint32_t timeout_ms);
    bool PopChunk(std::vector<uint8_t>& out_chunk, size_t& out_remaining);

private:
    TsmfParser tsmf_;
    std::mutex tsmf_mutex_;

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::vector<uint8_t>> ts_queue_;
    size_t queued_bytes_ = 0;
    size_t max_queue_bytes_ = 4 * 1024 * 1024;
    uint64_t tsmf_gen_ = 0;
    uint64_t queue_gen_ = 0;
    bool active_ = false;
    bool stream_error_ = false;
};

} // namespace xbox_isdbc