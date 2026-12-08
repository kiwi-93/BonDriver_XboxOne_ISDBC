#include "core/tsmf_parser.h"

#include <chrono>
#include <cstring>

namespace xbox_isdbc {

namespace {

constexpr uint32_t kMpeg2CrcPoly = 0x04C11DB7U;

} // namespace

uint32_t TsmfParser::Mpeg2Crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (static_cast<uint32_t>(data[i]) << 24);
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x80000000U) {
                crc = (crc << 1) ^ kMpeg2CrcPoly;
            } else {
                crc <<= 1;
            }
        }
    }
    return crc;
}

bool TsmfParser::ParseTsmfHeader(const uint8_t* buf, size_t len, TsmfHeader& out_header) {
    if (!buf || len < kTsPacketSize) {
        return false;
    }
    if (buf[0] != kTsSyncByte) {
        return false;
    }

    // Check TEI=0, PUSI=0, TP=0, PID=0x002F
    uint16_t frame_pid = static_cast<uint16_t>((buf[1] << 8) | buf[2]);
    if (frame_pid != kTsmfPid) {
        return false;
    }

    // Adaptation field control must be payload-only (01) and no scrambling (00)
    if ((buf[3] & 0xF0) != 0x10) {
        return false;
    }

    uint16_t frame_sync = static_cast<uint16_t>(((buf[4] << 8) | buf[5]) & 0x1FFF);
    if (frame_sync != kFrameSyncNormal && frame_sync != kFrameSyncInverted) {
        return false;
    }

    if (Mpeg2Crc32(buf + 4, kTsPacketSize - 4) != 0) {
        return false;
    }

    uint8_t rel_mode = static_cast<uint8_t>((buf[6] >> 4) & 0x01);
    uint8_t frame_type = static_cast<uint8_t>(buf[6] & 0x0F);
    if (rel_mode != 0x00 || (frame_type != 0x01 && frame_type != 0x02)) {
        return false;
    }

    out_header = TsmfHeader{};
    out_header.continuity_counter = static_cast<uint8_t>(buf[3] & 0x0F);
    out_header.frame_sync = frame_sync;
    out_header.version_number = static_cast<uint8_t>((buf[6] >> 5) & 0x07);
    out_header.relative_stream_number_mode = rel_mode;
    out_header.frame_type = frame_type;
    out_header.emergency_indicator = static_cast<uint8_t>(buf[72] & 0x01);

    for (int i = 0; i < 15; ++i) {
        auto& info = out_header.stream_info[static_cast<size_t>(i)];
        info.stream_status = static_cast<uint8_t>(
            (buf[7 + (i / 8)] & (0x80 >> (i % 8))) >> (7 - (i % 8)));
        info.stream_id = static_cast<uint16_t>((buf[9 + i * 4] << 8) | buf[10 + i * 4]);
        info.original_network_id = static_cast<uint16_t>((buf[11 + i * 4] << 8) | buf[12 + i * 4]);
        info.receive_status = static_cast<uint8_t>(
            (buf[69 + (i / 4)] & (0xC0 >> ((i % 4) * 2))) >> ((3 - (i % 4)) * 2));
        if (frame_type == 0x02) {
            info.ts_type = static_cast<uint8_t>(
                (buf[125 + (i / 8)] & (0x80 >> (i % 8))) >> (7 - (i % 8)));
        } else {
            info.ts_type = 1;
        }
    }

    for (int i = 0; i < 52; ++i) {
        out_header.relative_stream_number[static_cast<size_t>(i)] = static_cast<uint8_t>(
            (buf[73 + (i / 2)] & (0xF0 >> ((i % 2) * 4))) >> ((1 - (i % 2)) * 4));
    }

    return true;
}

void TsmfParser::SetHeaderCallback(HeaderCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    header_cb_ = std::move(cb);
}

void TsmfParser::Configure(TsmfMode mode, uint16_t tsid, uint16_t onid, uint8_t relative_ts_num,
                           bool delete_null_packets) {
    std::lock_guard<std::mutex> lock(mutex_);
    mode_ = mode;
    target_tsid_ = tsid;
    target_onid_ = onid;
    target_rel_ts_ = relative_ts_num;
    delete_null_packets_ = delete_null_packets;
    reset_pending_ = true;
}

void TsmfParser::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    reset_pending_ = true;
}

bool TsmfParser::HasValidHeader() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_header_;
}

TsmfHeader TsmfParser::GetLastHeader() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_header_;
}

bool TsmfParser::SyncPacket(const uint8_t* buf, size_t len, size_t& out_truncate) {
    out_truncate = 0;
    if (len < kTsPacketSize * 3) {
        return false;
    }
    const size_t limit = len - kTsPacketSize * 2;
    for (size_t i = 0; i < limit; ++i) {
        if (buf[i] == kTsSyncByte &&
            buf[i + kTsPacketSize] == kTsSyncByte &&
            buf[i + kTsPacketSize * 2] == kTsSyncByte) {
            out_truncate = i;
            return true;
        }
    }
    out_truncate = limit;
    return false;
}

bool TsmfParser::IsValidTlvPacketType(uint8_t pkt_type) {
    return pkt_type == 0x01 || pkt_type == 0x02 || pkt_type == 0x03 ||
           pkt_type == 0xFE || pkt_type == 0xFF;
}

void TsmfParser::FlushTlvPackets(bool del_null, std::vector<uint8_t>& out_packets) {
    size_t pos = 0;
    while (tlv_buf_.size() - pos >= 4) {
        if (tlv_buf_[pos] != kTlvSyncByte || !IsValidTlvPacketType(tlv_buf_[pos + 1])) {
            tlv_buf_.clear();
            tlv_synced_ = false;
            return;
        }
        uint16_t payload_len = static_cast<uint16_t>((tlv_buf_[pos + 2] << 8) | tlv_buf_[pos + 3]);
        size_t total_len = 4U + static_cast<size_t>(payload_len);
        if (tlv_buf_.size() - pos < total_len) {
            break;
        }
        if (!del_null || tlv_buf_[pos + 1] != 0xFF) {
            out_packets.insert(out_packets.end(),
                               tlv_buf_.data() + pos,
                               tlv_buf_.data() + pos + total_len);
        }
        pos += total_len;
    }
    if (pos > 0) {
        tlv_buf_.erase(tlv_buf_.begin(), tlv_buf_.begin() + static_cast<ptrdiff_t>(pos));
    }
}

void TsmfParser::ProcessSplitTlvUnit(const uint8_t* pkt, bool del_null, std::vector<uint8_t>& out_packets) {
    if ((pkt[1] & 0x80) != 0) {
        tlv_buf_.clear();
        tlv_synced_ = false;
        return;
    }

    uint16_t pid = static_cast<uint16_t>(((pkt[1] & 0x1F) << 8) | pkt[2]);
    if (pid != kSplitTlvPid) {
        return;
    }

    const bool pusi = (pkt[1] & 0x40) != 0;
    if (pusi) {
        uint8_t ptr = pkt[3];
        if (ptr > 184) {
            tlv_buf_.clear();
            tlv_synced_ = false;
            return;
        }
        if (tlv_synced_ && ptr > 0) {
            tlv_buf_.insert(tlv_buf_.end(), pkt + 4, pkt + 4 + ptr);
            FlushTlvPackets(del_null, out_packets);
        }
        tlv_buf_.clear();
        tlv_synced_ = (4U + ptr < kTsPacketSize);
        if (tlv_synced_) {
            tlv_buf_.insert(tlv_buf_.end(), pkt + 4 + ptr, pkt + kTsPacketSize);
            FlushTlvPackets(del_null, out_packets);
        }
    } else {
        if (!tlv_synced_) {
            return;
        }
        tlv_buf_.insert(tlv_buf_.end(), pkt + 3, pkt + kTsPacketSize);
        FlushTlvPackets(del_null, out_packets);
    }
}

void TsmfParser::ProcessTsPacket(const uint8_t* pkt, TsmfMode mode,
                                 uint16_t tsid, uint16_t onid, uint8_t rel_ts, bool del_null,
                                 std::vector<uint8_t>& out_packets) {
    if (pkt[0] != kTsSyncByte) {
        ts_synced_ = false;
        slot_counter_ = -1;
        tlv_buf_.clear();
        tlv_synced_ = false;
        has_last_tsmf_cc_ = false;
        return;
    }

    // Always inspect for TSMF header if present (useful for diagnostics/scanner even in Off mode)
    TsmfHeader hdr{};
    if (ParseTsmfHeader(pkt, kTsPacketSize, hdr)) {
        if (has_last_tsmf_cc_ &&
            hdr.continuity_counter != static_cast<uint8_t>((last_tsmf_cc_ + 1) & 0x0F)) {
            tlv_buf_.clear();
            tlv_synced_ = false;
        }
        last_tsmf_cc_ = hdr.continuity_counter;
        has_last_tsmf_cc_ = true;

        HeaderCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_header_ = hdr;
            has_header_ = true;
            cb = header_cb_;
        }
        header_count_.fetch_add(1);
        if (cb) {
            cb(hdr);
        }
        slot_counter_ = 0;
        if (mode == TsmfMode::Off || (mode == TsmfMode::Tsid && tsid == 0xFFFF)) {
            outputting_tlv_.store(false);
            out_packets.insert(out_packets.end(), pkt, pkt + kTsPacketSize);
        }
        return;
    }

    if (mode == TsmfMode::Off || (mode == TsmfMode::Tsid && tsid == 0xFFFF)) {
        outputting_tlv_.store(false);
        uint16_t pid = static_cast<uint16_t>(((pkt[1] & 0x1F) << 8) | pkt[2]);
        if (!del_null || pid != 0x1FFF) {
            out_packets.insert(out_packets.end(), pkt, pkt + kTsPacketSize);
        }
        return;
    }

    if (slot_counter_ < 0 || slot_counter_ >= 52) {
        return;
    }

    const int current_slot = slot_counter_;
    slot_counter_++;

    TsmfHeader cur_hdr{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!has_header_) {
            return;
        }
        cur_hdr = last_header_;
    }

    int target_ts_num = 0;
    if (mode == TsmfMode::Relative) {
        target_ts_num = static_cast<int>(rel_ts);
    } else if (mode == TsmfMode::Tsid) {
        for (int i = 0; i < 15; ++i) {
            const auto& si = cur_hdr.stream_info[static_cast<size_t>(i)];
            if (si.stream_status != 0 && si.stream_id == tsid &&
                (onid == 0xFFFF || si.original_network_id == onid)) {
                target_ts_num = i + 1;
                break;
            }
        }
    } else if (mode == TsmfMode::Tlv) {
        if (tsid != 0xFFFF) {
            for (int i = 0; i < 15; ++i) {
                const auto& si = cur_hdr.stream_info[static_cast<size_t>(i)];
                if (si.stream_status != 0 && si.stream_id == tsid &&
                    (onid == 0xFFFF || si.original_network_id == onid)) {
                    target_ts_num = i + 1;
                    break;
                }
            }
        } else if (rel_ts >= 1 && rel_ts <= 15) {
            target_ts_num = static_cast<int>(rel_ts);
        } else {
            for (int i = 0; i < 15; ++i) {
                const auto& si = cur_hdr.stream_info[static_cast<size_t>(i)];
                if (si.stream_status != 0 && si.ts_type == 0) {
                    target_ts_num = i + 1;
                    break;
                }
            }
        }
    }

    if (target_ts_num < 1 || target_ts_num > 15) {
        return;
    }
    const auto& target_info = cur_hdr.stream_info[static_cast<size_t>(target_ts_num - 1)];
    if (target_info.stream_status == 0) {
        return;
    }

    if (cur_hdr.relative_stream_number[static_cast<size_t>(current_slot)] !=
        static_cast<uint8_t>(target_ts_num)) {
        return;
    }

    const bool is_tlv = (mode == TsmfMode::Tlv) || (target_info.ts_type == 0);
    outputting_tlv_.store(is_tlv);

    if (!is_tlv) {
        uint16_t pid = static_cast<uint16_t>(((pkt[1] & 0x1F) << 8) | pkt[2]);
        if (!del_null || pid != 0x1FFF) {
            out_packets.insert(out_packets.end(), pkt, pkt + kTsPacketSize);
        }
    } else {
        ProcessSplitTlvUnit(pkt, del_null, out_packets);
    }
}

void TsmfParser::Process(const uint8_t* data, size_t len, std::vector<uint8_t>& out_packets) {
    if (!data || len == 0) {
        return;
    }

    TsmfMode mode;
    uint16_t tsid;
    uint16_t onid;
    uint8_t rel_ts;
    bool del_null;
    bool need_reset;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        mode = mode_;
        tsid = target_tsid_;
        onid = target_onid_;
        rel_ts = target_rel_ts_;
        del_null = delete_null_packets_;
        need_reset = reset_pending_;
        reset_pending_ = false;
    }

    if (need_reset) {
        leftover_.clear();
        tlv_buf_.clear();
        ts_synced_ = false;
        tlv_synced_ = false;
        has_last_tsmf_cc_ = false;
        slot_counter_ = -1;
        outputting_tlv_.store(false);
        header_count_.store(0);
        std::lock_guard<std::mutex> lock(mutex_);
        has_header_ = false;
    }

    leftover_.insert(leftover_.end(), data, data + len);

    size_t pos = 0;
    while (pos < leftover_.size()) {
        if (!ts_synced_) {
            size_t trunc = 0;
            bool found = SyncPacket(leftover_.data() + pos, leftover_.size() - pos, trunc);
            pos += trunc;
            if (!found) {
                break;
            }
            ts_synced_ = true;
        }

        if (leftover_.size() - pos < kTsPacketSize) {
            break;
        }

        const uint8_t* pkt = leftover_.data() + pos;
        if (pkt[0] != kTsSyncByte) {
            ts_synced_ = false;
            slot_counter_ = -1;
            tlv_buf_.clear();
            tlv_synced_ = false;
            has_last_tsmf_cc_ = false;
            continue;
        }

        ProcessTsPacket(pkt, mode, tsid, onid, rel_ts, del_null, out_packets);
        pos += kTsPacketSize;
    }

    if (pos > 0) {
        leftover_.erase(leftover_.begin(), leftover_.begin() + static_cast<ptrdiff_t>(pos));
    }
}

ChannelStreamPipeline::ChannelStreamPipeline(size_t max_queue_bytes) {
    SetMaxQueueBytes(max_queue_bytes);
}

void ChannelStreamPipeline::SetMaxQueueBytes(size_t max_bytes) {
    if (max_bytes < 65536U) {
        max_bytes = 65536U;
    }
    std::lock_guard<std::mutex> lock(queue_mutex_);
    max_queue_bytes_ = max_bytes;
}

void ChannelStreamPipeline::SetActive(bool active) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    active_ = active;
    if (!active_) {
        ts_queue_.clear();
        queued_bytes_ = 0;
        stream_error_ = false;
    }
    queue_cv_.notify_all();
}

void ChannelStreamPipeline::SwitchAndPurge(TsmfMode mode, uint16_t tsid, uint16_t onid, uint8_t rel_ts,
                                           bool delete_null_packets) {
    std::lock_guard<std::mutex> tlock(tsmf_mutex_);
    std::lock_guard<std::mutex> qlock(queue_mutex_);
    ++tsmf_gen_;
    queue_gen_ = tsmf_gen_;
    tsmf_.Configure(mode, tsid, onid, rel_ts, delete_null_packets);
    ts_queue_.clear();
    queued_bytes_ = 0;
    stream_error_ = false;
    queue_cv_.notify_all();
}

void ChannelStreamPipeline::Purge() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    ts_queue_.clear();
    queued_bytes_ = 0;
}

void ChannelStreamPipeline::ProcessAndEnqueue(const uint8_t* data, size_t size) {
    if (!data || size == 0) {
        return;
    }

    std::lock_guard<std::mutex> tlock(tsmf_mutex_);
    const uint64_t g = tsmf_gen_;

    std::vector<uint8_t> filtered;
    filtered.reserve(size);
    tsmf_.Process(data, size, filtered);
    if (filtered.empty()) {
        return;
    }

    std::lock_guard<std::mutex> qlock(queue_mutex_);
    if (!active_ || stream_error_ || g != queue_gen_) {
        return;
    }
    while (!ts_queue_.empty() && (queued_bytes_ + filtered.size() > max_queue_bytes_)) {
        queued_bytes_ -= ts_queue_.front().size();
        ts_queue_.pop_front();
    }
    queued_bytes_ += filtered.size();
    ts_queue_.push_back(std::move(filtered));
    queue_cv_.notify_all();
}

void ChannelStreamPipeline::NotifyStreamError() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    stream_error_ = true;
    queue_cv_.notify_all();
}

bool ChannelStreamPipeline::HasStreamError() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return stream_error_;
}

size_t ChannelStreamPipeline::ReadyCount() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return ts_queue_.size();
}

StreamWaitResult ChannelStreamPipeline::Wait(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    if (!active_) {
        return StreamWaitResult::Error;
    }
    if (!ts_queue_.empty()) {
        return StreamWaitResult::Ready;
    }
    if (stream_error_) {
        return StreamWaitResult::Error;
    }
    if (timeout_ms == 0) {
        return StreamWaitResult::Timeout;
    }

    bool signaled = queue_cv_.wait_for(
        lock,
        std::chrono::milliseconds(timeout_ms),
        [this]() { return !active_ || stream_error_ || !ts_queue_.empty(); });

    if (!active_) {
        return StreamWaitResult::Error;
    }
    if (!ts_queue_.empty()) {
        return StreamWaitResult::Ready;
    }
    if (stream_error_) {
        return StreamWaitResult::Error;
    }
    return signaled ? StreamWaitResult::Ready : StreamWaitResult::Timeout;
}

bool ChannelStreamPipeline::PopChunk(std::vector<uint8_t>& out_chunk, size_t& out_remaining) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (ts_queue_.empty()) {
        out_remaining = 0;
        return false;
    }
    out_chunk = std::move(ts_queue_.front());
    ts_queue_.pop_front();
    queued_bytes_ -= out_chunk.size();
    out_remaining = ts_queue_.size();
    return true;
}

} // namespace xbox_isdbc
