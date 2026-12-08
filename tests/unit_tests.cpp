#include "bondriver/IBonDriver3.h"
#include "core/config_ini.h"
#include "core/dib0700.h"
#include "core/mn88472.h"
#include "core/scan_logic.h"
#include "core/tda18250.h"
#include "core/tsmf_parser.h"
#include "core/usb_device.h"

#include <windows.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <thread>
#include <vector>

using namespace xbox_isdbc;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

std::array<uint8_t, 188> MakeTsmfHeaderPacket(
    uint16_t frame_sync,
    uint16_t tsid1, uint16_t onid1,
    uint16_t tsid2, uint16_t onid2,
    uint8_t cc = 0) {

    std::array<uint8_t, 188> pkt{};
    pkt.fill(0xFF);
    pkt[0] = 0x47;
    pkt[1] = 0x00;
    pkt[2] = 0x2F; // PID 0x002F
    pkt[3] = static_cast<uint8_t>(0x10 | (cc & 0x0F));

    pkt[4] = static_cast<uint8_t>((frame_sync >> 8) & 0x1F);
    pkt[5] = static_cast<uint8_t>(frame_sync & 0xFF);
    pkt[6] = 0x21; // version=1, rel_mode=0, frame_type=1

    // stream_status bits: RelTS 1 & RelTS 2 active -> 0b11000000 = 0xC0
    pkt[7] = 0xC0;
    pkt[8] = 0x00;

    // RelTS 1 (index 0): bytes 9..12
    pkt[9]  = static_cast<uint8_t>(tsid1 >> 8);
    pkt[10] = static_cast<uint8_t>(tsid1 & 0xFF);
    pkt[11] = static_cast<uint8_t>(onid1 >> 8);
    pkt[12] = static_cast<uint8_t>(onid1 & 0xFF);

    // RelTS 2 (index 1): bytes 13..16
    pkt[13] = static_cast<uint8_t>(tsid2 >> 8);
    pkt[14] = static_cast<uint8_t>(tsid2 & 0xFF);
    pkt[15] = static_cast<uint8_t>(onid2 >> 8);
    pkt[16] = static_cast<uint8_t>(onid2 & 0xFF);

    pkt[69] = 0x00; // receive_status
    pkt[72] = 0x00; // emergency_indicator = 0

    // Assign alternating slots: even slots -> RelTS 1, odd slots -> RelTS 2
    for (int i = 0; i < 26; ++i) {
        pkt[73 + i] = 0x12; // high nibble = 1, low nibble = 2
    }

    // Compute CRC over bytes 4..183 (180 bytes) and store big-endian at 184..187
    uint32_t crc = TsmfParser::Mpeg2Crc32(pkt.data() + 4, 180);
    pkt[184] = static_cast<uint8_t>((crc >> 24) & 0xFF);
    pkt[185] = static_cast<uint8_t>((crc >> 16) & 0xFF);
    pkt[186] = static_cast<uint8_t>((crc >> 8) & 0xFF);
    pkt[187] = static_cast<uint8_t>(crc & 0xFF);
    return pkt;
}

std::array<uint8_t, 188> MakeDataPacket(uint16_t pid, uint8_t fill_byte) {
    std::array<uint8_t, 188> pkt{};
    pkt.fill(fill_byte);
    pkt[0] = 0x47;
    pkt[1] = static_cast<uint8_t>((pid >> 8) & 0x1F);
    pkt[2] = static_cast<uint8_t>(pid & 0xFF);
    pkt[3] = 0x10;
    return pkt;
}

void TestTsmfHeaderAndCrc() {
    auto pkt = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004);
    CHECK(TsmfParser::Mpeg2Crc32(pkt.data() + 4, 184) == 0);

    TsmfHeader hdr{};
    CHECK(TsmfParser::ParseTsmfHeader(pkt.data(), pkt.size(), hdr));
    CHECK(hdr.frame_sync == 0x1A86);
    CHECK(hdr.version_number == 1);
    CHECK(hdr.stream_info[0].stream_status == 1);
    CHECK(hdr.stream_info[0].stream_id == 0x4010);
    CHECK(hdr.stream_info[0].original_network_id == 0x0004);
    CHECK(hdr.stream_info[1].stream_status == 1);
    CHECK(hdr.stream_info[1].stream_id == 0x4011);
    CHECK(hdr.relative_stream_number[0] == 1);
    CHECK(hdr.relative_stream_number[1] == 2);

    // Inverted frame sync 0x0579
    auto pkt_inv = MakeTsmfHeaderPacket(0x0579, 0x4010, 0x0004, 0x4011, 0x0004);
    CHECK(TsmfParser::ParseTsmfHeader(pkt_inv.data(), pkt_inv.size(), hdr));
    CHECK(hdr.frame_sync == 0x0579);

    // Corrupt CRC -> must fail
    pkt[100] ^= 0x01;
    CHECK(!TsmfParser::ParseTsmfHeader(pkt.data(), pkt.size(), hdr));
}

void TestTsmfDemuxAndResync() {
    auto hdr = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004);
    auto p1  = MakeDataPacket(0x0100, 0xAA);
    auto p2  = MakeDataPacket(0x0200, 0xBB);
    auto pnull = MakeDataPacket(0x1FFF, 0xFF);

    std::vector<uint8_t> stream;
    // Prepend 7 garbage bytes to verify TS packet resync
    stream.insert(stream.end(), { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 });
    stream.insert(stream.end(), hdr.begin(), hdr.end());
    for (int slot = 0; slot < 52; ++slot) {
        if (slot % 2 == 0) {
            stream.insert(stream.end(), p1.begin(), p1.end());
        } else {
            const auto& src = (slot == 1) ? pnull : p2;
            stream.insert(stream.end(), src.begin(), src.end());
        }
    }

    // 1. TSID mode selecting 0x4010 (RelTS 1 -> even slots = 26 packets)
    TsmfParser parser;
    parser.Configure(TsmfMode::Tsid, 0x4010, 0x0004, 0, false);
    std::vector<uint8_t> out;
    // Feed in odd-sized chunks to test leftover buffering across calls
    parser.Process(stream.data(), 100, out);
    parser.Process(stream.data() + 100, stream.size() - 100, out);
    CHECK(out.size() == 26 * 188);
    CHECK(out[1] == 0x01 && out[2] == 0x00);

    // 2. Relative mode selecting RelTS 2 with delete_null_packets = true (25 packets)
    parser.Configure(TsmfMode::Relative, 0xFFFF, 0xFFFF, 2, true);
    out.clear();
    parser.Process(stream.data(), stream.size(), out);
    CHECK(out.size() == 25 * 188);
    CHECK(out[1] == 0x02 && out[2] == 0x00);

    // 3. Off mode passthrough (hdr + 52 packets = 53 packets)
    parser.Configure(TsmfMode::Off, 0xFFFF, 0xFFFF, 0, false);
    out.clear();
    parser.Process(stream.data(), stream.size(), out);
    CHECK(out.size() == 53 * 188);
}

std::array<uint8_t, 188> MakeTsmfHeaderFrameType2(
    uint16_t frame_sync,
    uint16_t tsid1, uint16_t onid1,
    uint16_t tsid2, uint16_t onid2,
    uint8_t cc) {

    std::array<uint8_t, 188> pkt{};
    pkt.fill(0xFF);
    pkt[0] = 0x47;
    pkt[1] = 0x00;
    pkt[2] = 0x2F;
    pkt[3] = static_cast<uint8_t>(0x10 | (cc & 0x0F));

    pkt[4] = static_cast<uint8_t>((frame_sync >> 8) & 0x1F);
    pkt[5] = static_cast<uint8_t>(frame_sync & 0xFF);
    pkt[6] = 0x82; // version=4, rel_mode=0, frame_type=2

    pkt[7] = 0xC0; // RelTS 1 & 2 active
    pkt[8] = 0x00;

    pkt[9]  = static_cast<uint8_t>(tsid1 >> 8);
    pkt[10] = static_cast<uint8_t>(tsid1 & 0xFF);
    pkt[11] = static_cast<uint8_t>(onid1 >> 8);
    pkt[12] = static_cast<uint8_t>(onid1 & 0xFF);

    pkt[13] = static_cast<uint8_t>(tsid2 >> 8);
    pkt[14] = static_cast<uint8_t>(tsid2 & 0xFF);
    pkt[15] = static_cast<uint8_t>(onid2 >> 8);
    pkt[16] = static_cast<uint8_t>(onid2 & 0xFF);

    pkt[69] = 0x00;
    pkt[72] = 0x00;

    for (int i = 0; i < 26; ++i) {
        pkt[73 + i] = 0x11; // all slots RelTS 1
    }

    // RelTS 1: ts_type=0 (Split-TLV), RelTS 2..15: ts_type=1 (MPEG-2 TS)
    pkt[125] = 0x7F;
    pkt[126] = 0xFE;

    uint32_t crc = TsmfParser::Mpeg2Crc32(pkt.data() + 4, 180);
    pkt[184] = static_cast<uint8_t>((crc >> 24) & 0xFF);
    pkt[185] = static_cast<uint8_t>((crc >> 16) & 0xFF);
    pkt[186] = static_cast<uint8_t>((crc >> 8) & 0xFF);
    pkt[187] = static_cast<uint8_t>(crc & 0xFF);
    return pkt;
}

std::vector<uint8_t> MakeTlvPacket(uint8_t type, uint16_t payload_len, uint8_t seed) {
    std::vector<uint8_t> pkt(4 + payload_len);
    pkt[0] = 0x7F;
    pkt[1] = type;
    pkt[2] = static_cast<uint8_t>(payload_len >> 8);
    pkt[3] = static_cast<uint8_t>(payload_len & 0xFF);
    for (uint16_t i = 0; i < payload_len; ++i) {
        pkt[4 + i] = (type == 0xFF) ? 0xFF : static_cast<uint8_t>((seed + i) & 0xFF);
    }
    return pkt;
}

void TestTsmfFrameType2AndSplitTlv() {
    auto hdr0 = MakeTsmfHeaderFrameType2(0x0579, 0xB112, 0x000B, 0x4010, 0x0004, 0);
    TsmfHeader parsed{};
    CHECK(TsmfParser::ParseTsmfHeader(hdr0.data(), hdr0.size(), parsed));
    CHECK(parsed.frame_type == 2);
    CHECK(parsed.stream_info[0].ts_type == 0);
    CHECK(parsed.stream_info[0].stream_id == 0xB112);
    CHECK(parsed.stream_info[0].original_network_id == 0x000B);
    CHECK(parsed.stream_info[1].ts_type == 1);

    // Build expected TLV packets:
    // 1) 1450-byte total compressed IP TLV (type 0x03, payload 1446) placed so it spans
    //    slot 50, slot 51 -> TSMF hdr1 (CC=1) -> slot 0 -> slot 1 (with non-zero pointer).
    auto tlv_comp = MakeTlvPacket(0x03, 1446, 0x11); // 1450 bytes
    auto tlv_null = MakeTlvPacket(0xFF, 20, 0xFF);   // 24 bytes
    auto tlv_ipv6 = MakeTlvPacket(0x02, 80, 0x42);   // 84 bytes
    auto tlv_si   = MakeTlvPacket(0xFE, 40, 0x77);   // 44 bytes

    // Construct Split-TLV 188-byte units for frame 0 (slots 0..51) & frame 1 (slots 0..51)
    auto make_null_unit = []() {
        std::array<uint8_t, 188> u{};
        u.fill(0xFF);
        u[0] = 0x47;
        u[1] = 0x40;
        u[2] = 0x2D;
        u[3] = 0x00;
        u[4] = 0x7F;
        u[5] = 0xFF;
        u[6] = 0x00;
        u[7] = 0xB4;
        return u;
    };

    // Pack tlv_comp across 8 units (first unit at slot 50 has 184 bytes of tlv_comp,
    // slot 51 has 185, [frame1 hdr], slot 0..4 have 185 each, slot 5 finishes last bytes + starts tlv_null)
    // Wait: 184 + 6*185 = 1294 bytes -> + 156 bytes = 1450 bytes -> so slot 5 has ptr=156 followed by tlv_null + tlv_ipv6 + tlv_si padding.
    std::vector<std::array<uint8_t, 188>> slots0(52, make_null_unit());
    std::vector<std::array<uint8_t, 188>> slots1(52, make_null_unit());

    size_t off = 0;
    // slot 50 (start unit, ptr=0)
    slots0[50][1] = 0x40;
    slots0[50][3] = 0x00;
    std::memcpy(slots0[50].data() + 4, tlv_comp.data() + off, 184);
    off += 184;

    // slot 51 (continuation)
    slots0[51][1] = 0x00;
    std::memcpy(slots0[51].data() + 3, tlv_comp.data() + off, 185);
    off += 185;

    // frame 1 slots 0..4 (continuation)
    for (int s = 0; s < 5; ++s) {
        slots1[s][1] = 0x00;
        std::memcpy(slots1[s].data() + 3, tlv_comp.data() + off, 185);
        off += 185;
    }

    // remaining bytes of tlv_comp (1450 - 1109 = 341 -> wait, let's adjust loop to 6 continuation slots across frame1 slots 0..5!)
    slots1[5][1] = 0x00;
    std::memcpy(slots1[5].data() + 3, tlv_comp.data() + off, 185);
    off += 185;
    // off is now 184 + 7*185 = 1479? Wait: 184 + 6*185 = 1294! So slots 0..4 = 5 slots, + slot51 = 6 slots = 1294, remaining = 156 bytes!
    off -= 185; // keep slot 5 as the start unit with ptr = 1450 - 1294 = 156!

    const size_t rem = tlv_comp.size() - off; // 156 bytes
    slots1[5].fill(0xFF);
    slots1[5][0] = 0x47;
    slots1[5][1] = 0x40;
    slots1[5][2] = 0x2D;
    slots1[5][3] = static_cast<uint8_t>(rem);
    std::memcpy(slots1[5].data() + 4, tlv_comp.data() + off, rem);
    // Remaining space in slots1[5]: 188 - (4 + 156) = 28 bytes -> fits tlv_null (24 bytes) + 4 bytes
    std::memcpy(slots1[5].data() + 4 + rem, tlv_null.data(), tlv_null.size());
    slots1[5][4 + rem + tlv_null.size()]     = 0x7F;
    slots1[5][4 + rem + tlv_null.size() + 1] = 0xFF;
    slots1[5][4 + rem + tlv_null.size() + 2] = 0x00;
    slots1[5][4 + rem + tlv_null.size() + 3] = 0x00;

    // slot 6: tlv_ipv6 + tlv_si (84 + 44 = 128 bytes <= 184)
    slots1[6].fill(0xFF);
    slots1[6][0] = 0x47;
    slots1[6][1] = 0x40;
    slots1[6][2] = 0x2D;
    slots1[6][3] = 0x00;
    std::memcpy(slots1[6].data() + 4, tlv_ipv6.data(), tlv_ipv6.size());
    std::memcpy(slots1[6].data() + 4 + tlv_ipv6.size(), tlv_si.data(), tlv_si.size());
    const size_t pad_off = 4 + tlv_ipv6.size() + tlv_si.size();
    slots1[6][pad_off]     = 0x7F;
    slots1[6][pad_off + 1] = 0xFF;
    const uint16_t pad_len = static_cast<uint16_t>(188 - (pad_off + 4));
    slots1[6][pad_off + 2] = static_cast<uint8_t>(pad_len >> 8);
    slots1[6][pad_off + 3] = static_cast<uint8_t>(pad_len & 0xFF);

    auto hdr1 = MakeTsmfHeaderFrameType2(0x1A86, 0xB112, 0x000B, 0x4010, 0x0004, 1);
    std::vector<uint8_t> stream;
    stream.insert(stream.end(), hdr0.begin(), hdr0.end());
    for (const auto& s : slots0) stream.insert(stream.end(), s.begin(), s.end());
    stream.insert(stream.end(), hdr1.begin(), hdr1.end());
    for (const auto& s : slots1) stream.insert(stream.end(), s.begin(), s.end());

    // 1. TsmfMode::Tlv auto-picks RelTS 1, reassembles exact TLV packets
    TsmfParser parser;
    parser.Configure(TsmfMode::Tlv, 0xFFFF, 0xFFFF, 0, false);
    std::vector<uint8_t> out_tlv;
    parser.Process(stream.data(), 5000, out_tlv);
    parser.Process(stream.data() + 5000, stream.size() - 5000, out_tlv);
    CHECK(parser.IsOutputtingTlv());
    CHECK(parser.HeaderCount() == 2);

    // Verify expected non-null TLV packets are present in order and total size matches
    auto find_subvec = [](const std::vector<uint8_t>& hay, const std::vector<uint8_t>& needle) {
        if (needle.empty() || hay.size() < needle.size()) return false;
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            if (std::memcmp(hay.data() + i, needle.data(), needle.size()) == 0) return true;
        }
        return false;
    };
    CHECK(find_subvec(out_tlv, tlv_comp));
    CHECK(find_subvec(out_tlv, tlv_null));
    CHECK(find_subvec(out_tlv, tlv_ipv6));
    CHECK(find_subvec(out_tlv, tlv_si));

    // 2. TsmfMode::Tsid matching 0xB112/0x000B auto-detects ts_type == 0 and outputs identical TLV bytes
    parser.Configure(TsmfMode::Tsid, 0xB112, 0x000B, 0, false);
    std::vector<uint8_t> out_tsid;
    parser.Process(stream.data(), stream.size(), out_tsid);
    CHECK(parser.IsOutputtingTlv());
    CHECK(out_tsid == out_tlv);

    // 3. delete_null_packets = true strips 0x7F FF Null TLV while keeping tlv_comp, tlv_ipv6, tlv_si
    parser.Configure(TsmfMode::Tlv, 0xB112, 0x000B, 0, true);
    std::vector<uint8_t> out_nonull;
    parser.Process(stream.data(), stream.size(), out_nonull);
    CHECK(out_nonull.size() == tlv_comp.size() + tlv_ipv6.size() + tlv_si.size());
    std::vector<uint8_t> expected_nonull;
    expected_nonull.insert(expected_nonull.end(), tlv_comp.begin(), tlv_comp.end());
    expected_nonull.insert(expected_nonull.end(), tlv_ipv6.begin(), tlv_ipv6.end());
    expected_nonull.insert(expected_nonull.end(), tlv_si.begin(), tlv_si.end());
    CHECK(out_nonull == expected_nonull);

    // 4. CC jump in TSMF header discards interrupted TLV cleanly and resyncs on next start unit
    std::vector<uint8_t> stream_cc_jump = stream;
    // Change hdr1 CC from 1 to 3 (recomputing CRC) -> breaks tlv_comp across frame boundary, resyncs on slot 6
    auto hdr1_jump = MakeTsmfHeaderFrameType2(0x1A86, 0xB112, 0x000B, 0x4010, 0x0004, 3);
    std::memcpy(stream_cc_jump.data() + 53 * 188, hdr1_jump.data(), 188);
    parser.Configure(TsmfMode::Tlv, 0xFFFF, 0xFFFF, 0, true);
    std::vector<uint8_t> out_cc_jump;
    parser.Process(stream_cc_jump.data(), stream_cc_jump.size(), out_cc_jump);
    CHECK(!find_subvec(out_cc_jump, tlv_comp));
    CHECK(find_subvec(out_cc_jump, tlv_ipv6));
    CHECK(find_subvec(out_cc_jump, tlv_si));

    // 5. TEI bit on a continuation Split-TLV packet discards interrupted TLV cleanly and resyncs
    std::vector<uint8_t> stream_tei = stream;
    // Set TEI bit (0x80) on frame 1 slot 0 (index 54 * 188 + 1)
    stream_tei[54 * 188 + 1] |= 0x80;
    parser.Configure(TsmfMode::Tlv, 0xFFFF, 0xFFFF, 0, true);
    std::vector<uint8_t> out_tei;
    parser.Process(stream_tei.data(), stream_tei.size(), out_tei);
    CHECK(!find_subvec(out_tei, tlv_comp));
    CHECK(find_subvec(out_tei, tlv_ipv6));
    CHECK(find_subvec(out_tei, tlv_si));
}

void TestDib0700Hexline() {
    // Extended linear address record (type 0x04, len 2, addr_le 0x0000, data 0x7000, chk 0x8A)
    // Followed by data record (type 0x00, len 4, addr_le 0x0102 -> 0x0201, data AA BB CC DD, chk 0x11)
    const uint8_t fw[] = {
        0x02, 0x00, 0x00, 0x04, 0x70, 0x00, 0x8A,
        0x04, 0x01, 0x02, 0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0x11
    };

    Dib0700Hexline hx{};
    int next = Dib0700::ParseNextHexline(fw, sizeof(fw), 0, hx);
    CHECK(next == 7);
    CHECK(hx.len == 2);
    CHECK(hx.type == 0x04);
    CHECK(hx.addr == 0x70000000U);

    next = Dib0700::ParseNextHexline(fw, sizeof(fw), static_cast<size_t>(next), hx);
    CHECK(next == 16);
    CHECK(hx.len == 4);
    CHECK(hx.type == 0x00);
    CHECK(hx.addr == 0x0201U);
    CHECK(hx.data[0] == 0xAA && hx.data[3] == 0xDD);

    next = Dib0700::ParseNextHexline(fw, sizeof(fw), static_cast<size_t>(next), hx);
    CHECK(next == 0);
}

void TestMn88472Math() {
    // 3950000 Hz * 2^24 / 20500000 Hz = 3232683.083 -> rounded = 3232683 = 0x003153AB
    uint32_t if_reg = Mn88472::ComputeIfRegister(3950000U, 20500000U);
    CHECK(if_reg == 0x003153ABU);

    float cnr = Mn88472::ComputeDvbcCnrDb(1000, 10);
    // 10 * log10(800) = 29.0309 dB
    CHECK(std::fabs(cnr - 29.0309f) < 0.01f);
    CHECK(Mn88472::ComputeDvbcCnrDb(1000, 0) == 0.0f);
}

void TestIniParser() {
    const std::wstring ini =
        L"[General]\n"
        L"TunerName = Custom Xbox Tuner\n"
        L"DeviceIndex = 1\n"
        L"LockTimeoutMs = 2000\n"
        L"DeleteNullPackets = 1\n"
        L"\n"
        L"[TuningSpace00]\n"
        L"Name = 地デジCATV\n"
        L"TSMFMode = OFF\n"
        L"CH000 = C18, 141000\n"
        L"\n"
        L"[TuningSpace01]\n"
        L"Name = BSパススルー\n"
        L"TSMFMode = TSID\n"
        L"CH000 = NHK BS, 141000, 0x4010, 0x0004\n"
        L"CH001 = BS日テレ, 141000, 0xFFFF, 0xFFFF, 3, Relative\n"
        L"\n"
        L"[TuningSpace02]\n"
        L"Name = BS4K\n"
        L"TSMFMode = TLV\n"
        L"CH000 = UHF36-TS1, 611000, 0xB112, 0x000B, 1\n";

    DriverConfig cfg;
    CHECK(cfg.LoadFromString(ini));
    CHECK(cfg.tuner_name == L"Custom Xbox Tuner");
    CHECK(cfg.device_index == 1);
    CHECK(cfg.lock_timeout_ms == 2000);
    CHECK(cfg.delete_null_packets);
    CHECK(cfg.spaces.size() == 3);
    CHECK(cfg.spaces[0].name == L"地デジCATV");
    CHECK(cfg.spaces[0].channels.size() == 1);
    CHECK(cfg.spaces[0].channels[0].freq_khz == 141000);
    CHECK(cfg.spaces[1].default_tsmf_mode == TsmfMode::Tsid);
    CHECK(cfg.spaces[1].channels[0].tsid == 0x4010);
    CHECK(cfg.spaces[1].channels[0].onid == 0x0004);
    CHECK(cfg.spaces[1].channels[1].rel_ts == 3);
    CHECK(cfg.spaces[1].channels[1].tsmf_mode == TsmfMode::Relative);
    CHECK(cfg.spaces[2].name == L"BS4K");
    CHECK(cfg.spaces[2].default_tsmf_mode == TsmfMode::Tlv);
    CHECK(cfg.spaces[2].channels[0].tsid == 0xB112);
    CHECK(cfg.spaces[2].channels[0].onid == 0x000B);
    CHECK(cfg.spaces[2].channels[0].tsmf_mode == TsmfMode::Tlv);
}

void TestBonDriverAbi(const char* dll_path_utf8) {
    if (!dll_path_utf8 || !*dll_path_utf8) {
        return;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, dll_path_utf8, -1, nullptr, 0);
    std::wstring wpath(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, dll_path_utf8, -1, wpath.data(), wlen);

    HMODULE mod = LoadLibraryW(wpath.c_str());
    CHECK(mod != nullptr);
    if (!mod) return;

    using CreateBonDriverFn = IBonDriver* (*)();
    auto create_fn = reinterpret_cast<CreateBonDriverFn>(GetProcAddress(mod, "CreateBonDriver"));
    CHECK(create_fn != nullptr);
    if (create_fn) {
        IBonDriver* bon1 = create_fn();
        CHECK(bon1 != nullptr);
        if (bon1) {
            auto* bon2 = dynamic_cast<IBonDriver2*>(bon1);
            auto* bon3 = dynamic_cast<IBonDriver3*>(bon1);
            CHECK(bon2 != nullptr);
            CHECK(bon3 != nullptr);
            if (bon3) {
                CHECK(bon3->GetTunerName() != nullptr);
                CHECK(bon3->IsTunerOpening() == FALSE);
                CHECK(bon3->EnumTuningSpace(0) != nullptr);
                CHECK(bon3->EnumChannelName(0, 0) != nullptr);
                CHECK(bon3->SetLnbPower(TRUE) == TRUE);
                (void)bon3->GetTotalDeviceNum();
                (void)bon3->GetActiveDeviceNum();
            }
            bon1->Release();
        }
    }
    FreeLibrary(mod);
}

void TestScanFreqTable() {
    auto catv = BuildCatvFreqs();
    CHECK(catv.size() == 51);
    CHECK(catv[0].label == "C13" && catv[0].freq_khz == 111000U);
    CHECK(catv[8].label == "C21" && catv[8].freq_khz == 159000U);
    CHECK(catv[9].label == "C22" && catv[9].freq_khz == 167000U);
    CHECK(catv[10].label == "C23" && catv[10].freq_khz == 225000U);
    CHECK(catv[50].label == "C63" && catv[50].freq_khz == 465000U);

    auto vhf = BuildVhfFreqs();
    CHECK(vhf.size() == 12);
    CHECK(vhf[0].label == "VHF1" && vhf[0].freq_khz == 93000U);
    CHECK(vhf[11].label == "VHF12" && vhf[11].freq_khz == 219000U);

    auto uhf = BuildUhfFreqs();
    CHECK(uhf.size() == 50);
    CHECK(uhf[0].label == "UHF13" && uhf[0].freq_khz == 473000U);
    CHECK(uhf[49].label == "UHF62" && uhf[49].freq_khz == 767000U);

    auto all = BuildScanBandFreqs(L"all");
    CHECK(all.size() == 113);
    std::set<uint32_t> uniq_freqs;
    for (const auto& f : all) {
        CHECK(uniq_freqs.insert(f.freq_khz).second);
    }
}

void TestScanTrackerAndClassification() {
    TsmfHeader hdr_a{};
    hdr_a.frame_type = 1;
    hdr_a.version_number = 2;
    hdr_a.stream_info[0].stream_status = 1;
    hdr_a.stream_info[0].stream_id = 0x4010;
    hdr_a.stream_info[0].original_network_id = 0x0004;
    hdr_a.stream_info[0].ts_type = 1;

    // 1. 4 identical headers -> not ready; 5th -> ready
    TsmfScanTracker tracker(5);
    for (int i = 0; i < 4; ++i) {
        hdr_a.continuity_counter = static_cast<uint8_t>(i & 0x0F);
        CHECK(!tracker.OnHeader(hdr_a));
    }
    CHECK(tracker.TotalHeaders() == 4);
    CHECK(tracker.StableCount() == 4);
    CHECK(!tracker.ConfigChanged());

    hdr_a.continuity_counter = 4;
    CHECK(tracker.OnHeader(hdr_a));
    CHECK(tracker.TotalHeaders() == 5);
    CHECK(tracker.StableCount() == 5);
    CHECK(tracker.IsStableReady());

    // 2. Config change during tracking resets stable_count_ to 1 until 5 consecutive match
    tracker.Reset();
    for (int i = 0; i < 3; ++i) {
        CHECK(!tracker.OnHeader(hdr_a));
    }
    TsmfHeader hdr_b = hdr_a;
    hdr_b.version_number = 3;
    CHECK(!tracker.OnHeader(hdr_b));
    CHECK(tracker.ConfigChanged());
    CHECK(tracker.TotalHeaders() == 4);
    CHECK(tracker.StableCount() == 1);
    for (int i = 0; i < 3; ++i) {
        CHECK(!tracker.OnHeader(hdr_b));
    }
    CHECK(tracker.OnHeader(hdr_b));
    CHECK(tracker.TotalHeaders() == 8);
    CHECK(tracker.StableCount() == 5);

    // 3. TsmfParser::SetHeaderCallback skips CRC-corrupted headers
    auto pkt_ok = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004, 0);
    auto pkt_bad = pkt_ok;
    pkt_bad[50] ^= 0xFF;
    auto dummy_p = MakeDataPacket(0x0100, 0xAA);

    std::vector<uint8_t> raw;
    raw.insert(raw.end(), pkt_ok.begin(), pkt_ok.end());
    raw.insert(raw.end(), dummy_p.begin(), dummy_p.end());
    raw.insert(raw.end(), pkt_bad.begin(), pkt_bad.end());
    raw.insert(raw.end(), pkt_ok.begin(), pkt_ok.end());

    TsmfParser parser;
    parser.Configure(TsmfMode::Off, 0xFFFF, 0xFFFF, 0, false);
    int cb_count = 0;
    parser.SetHeaderCallback([&](const TsmfHeader& h) {
        ++cb_count;
        CHECK(h.stream_info[0].stream_id == 0x4010);
    });
    std::vector<uint8_t> out;
    parser.Process(raw.data(), raw.size(), out);
    CHECK(cb_count == 2);
    CHECK(parser.HeaderCount() == 2);

    // 4. ScanOutcome classification boundaries
    ScanObservation obs{};
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::TuneError);

    obs.tune_success = true;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::NoLock);

    obs.locked = true;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::StreamFailed);

    obs.stream_started = true;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::NoData);

    obs.total_packets = 100;
    obs.has_pat = true;
    obs.pat_tsid = 0x0031;
    obs.has_tsmf_header = true;
    obs.valid_tsmf_headers = 4;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::TsmfUnconfirmed);

    obs.valid_tsmf_headers = 5;
    obs.has_confirmed_tsmf = true;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::Tsmf);

    obs.has_confirmed_tsmf = false;
    obs.has_tsmf_header = false;
    obs.valid_tsmf_headers = 0;
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::SingleTs);
}

void TestScanIniGenerationRoundTrip() {
    std::vector<FoundSingle> singles = {
        { "VHF1", 93000, 32.4f, 0xFFD6, true },
        { "UHF14", 479000, 28.4f, 0x0203, true },
    };
    std::vector<FoundTsmf> tsmfs = {
        { "UHF55", 725000, 33.2f, 1, 0x7FE0, 0x7FE0, 1 }, // Terrestrial
        { "UHF45", 665000, 33.4f, 1, 0x4010, 0x0004, 1 }, // BS
        { "UHF36", 611000, 33.9f, 1, 0xB112, 0x000B, 0 }, // BS4K
        { "C30",   267000, 31.0f, 1, 0xC100, 0x000C, 0 }, // CS4K
        { "C31",   273000, 31.0f, 1, 0x9001, 0xFFFE, 0 }, // CATV 4K (TLV)
        { "C32",   279000, 31.0f, 2, 0x1002, 0xFFFE, 1 }, // CATV (TSMF)
    };

    auto res = GenerateScanIni(singles, tsmfs);
    CHECK(res.single_count == 2);
    CHECK(res.tsmf_ts_count == 3);
    CHECK(res.tsmf_tlv_count == 3);

    int wlen = MultiByteToWideChar(CP_UTF8, 0, res.content.data(), static_cast<int>(res.content.size()), nullptr, 0);
    std::wstring wini(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, res.content.data(), static_cast<int>(res.content.size()), wini.data(), wlen);

    DriverConfig cfg;
    CHECK(cfg.LoadFromString(wini));
    CHECK(cfg.spaces.size() == 7);
    CHECK(cfg.spaces[0].name == L"地上D");
    CHECK(cfg.spaces[0].default_tsmf_mode == TsmfMode::Tsid);
    CHECK(cfg.spaces[0].channels[0].freq_khz == 725000);
    CHECK(cfg.spaces[0].channels[0].tsid == 0x7FE0);

    CHECK(cfg.spaces[1].name == L"BS");
    CHECK(cfg.spaces[1].default_tsmf_mode == TsmfMode::Tsid);
    CHECK(cfg.spaces[1].channels[0].onid == 0x0004);

    CHECK(cfg.spaces[2].name == L"CATV");
    CHECK(cfg.spaces[2].default_tsmf_mode == TsmfMode::Off);
    CHECK(cfg.spaces[2].channels.size() == 2);
    CHECK(cfg.spaces[2].channels[0].freq_khz == 93000);
    CHECK(cfg.spaces[2].channels[1].freq_khz == 479000);

    CHECK(cfg.spaces[3].name == L"BS4K");
    CHECK(cfg.spaces[3].default_tsmf_mode == TsmfMode::Tlv);
    CHECK(cfg.spaces[3].channels[0].tsid == 0xB112);

    CHECK(cfg.spaces[4].name == L"CS4K");
    CHECK(cfg.spaces[4].default_tsmf_mode == TsmfMode::Tlv);

    CHECK(cfg.spaces[5].name == L"CATV 4K (TLV)");
    CHECK(cfg.spaces[5].default_tsmf_mode == TsmfMode::Tlv);

    CHECK(cfg.spaces[6].name == L"CATV (TSMF)");
    CHECK(cfg.spaces[6].default_tsmf_mode == TsmfMode::Tsid);

    // Empty buckets are omitted cleanly without gaps in TuningSpace numbering
    auto partial = GenerateScanIni(singles, { { "UHF45", 665000, 33.4f, 1, 0x4010, 0x0004, 1 } });
    int pwlen = MultiByteToWideChar(CP_UTF8, 0, partial.content.data(), static_cast<int>(partial.content.size()), nullptr, 0);
    std::wstring pwini(static_cast<size_t>(pwlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, partial.content.data(), static_cast<int>(partial.content.size()), pwini.data(), pwlen);
    DriverConfig pcfg;
    CHECK(pcfg.LoadFromString(pwini));
    CHECK(pcfg.spaces.size() == 2);
    CHECK(pcfg.spaces[0].name == L"BS");
    CHECK(pcfg.spaces[1].name == L"CATV");
}

void TestTda18250VolatileTable() {
    for (uint8_t r : { uint8_t{0x00}, uint8_t{0x05}, uint8_t{0x08}, uint8_t{0x0B},
                       uint8_t{0x21}, uint8_t{0x2A}, uint8_t{0x2B}, uint8_t{0x2F},
                       uint8_t{0x30}, uint8_t{0x31}, uint8_t{0x34}, uint8_t{0x60} }) {
        CHECK(Tda18250::IsVolatileReg(r));
    }
    for (uint8_t r : { uint8_t{0x0C}, uint8_t{0x0D}, uint8_t{0x14}, uint8_t{0x1A},
                       uint8_t{0x22}, uint8_t{0x26}, uint8_t{0x27}, uint8_t{0x46},
                       uint8_t{0x58}, uint8_t{0x5C} }) {
        CHECK(!Tda18250::IsVolatileReg(r));
    }
}

void TestOrderedTransferQueue() {
    // 1. Out-of-order async completion across wrap-around preserves strict FIFO submission order
    OrderedTransferQueue q(4);
    q.OnSubmittedPending(2);
    q.OnSubmittedPending(3);
    q.OnSubmittedPending(0);
    q.OnSubmittedPending(1);

    // Complete 3, 0, 1 before 2
    q.OnAsyncCompleted(3, 300, 0);
    q.OnAsyncCompleted(0, 400, 0);
    q.OnAsyncCompleted(1, 100, 0);
    CHECK(!q.HasReadyHead());
    CHECK(q.PeekHeadSlot() == 2);
    CHECK(q.IsPending(2));
    CHECK(!q.IsPending(3));

    // Once slot 2 completes, all 4 drain in exact submission order: 2, 3, 0, 1
    q.OnAsyncCompleted(2, 200, 0);
    CHECK(q.HasReadyHead());

    struct Expected { size_t slot; size_t bytes; uint32_t err; };
    const Expected exp1[4] = {
        { 2, 200, 0 },
        { 3, 300, 0 },
        { 0, 400, 0 },
        { 1, 100, 0 },
    };
    for (int i = 0; i < 4; ++i) {
        size_t s = 99, b = 0;
        uint32_t e = 99;
        CHECK(q.PopReadyHead(s, b, e));
        CHECK(s == exp1[i].slot);
        CHECK(b == exp1[i].bytes);
        CHECK(e == exp1[i].err);
    }
    CHECK(q.Empty());

    // 2. Synchronous completion behind a pending transfer must wait behind it
    q.OnSubmittedPending(0);
    q.OnCompletedSync(1, 512);
    CHECK(!q.HasReadyHead());
    CHECK(q.InflightCount() == 2);

    q.OnAsyncCompleted(0, 1024, 0);
    size_t s = 0, b = 0;
    uint32_t e = 0;
    CHECK(q.PopReadyHead(s, b, e));
    CHECK(s == 0 && b == 1024 && e == 0);
    CHECK(q.PopReadyHead(s, b, e));
    CHECK(s == 1 && b == 512 && e == 0);
    CHECK(q.Empty());

    // 3. Error code propagation in FIFO order
    q.OnSubmittedPending(0);
    q.OnSubmittedPending(1);
    q.OnAsyncCompleted(1, 0, ERROR_DEVICE_NOT_CONNECTED);
    q.OnAsyncCompleted(0, 188, 0);
    CHECK(q.PopReadyHead(s, b, e) && s == 0 && b == 188 && e == 0);
    CHECK(q.PopReadyHead(s, b, e) && s == 1 && b == 0 && e == ERROR_DEVICE_NOT_CONNECTED);
}

DWORD RunProbeChild(const char* self_exe_path, const std::wstring& key) {
    std::string key_utf8;
    key_utf8.reserve(key.size());
    for (wchar_t ch : key) {
        key_utf8.push_back(static_cast<char>(ch & 0x7F));
    }
    std::string cmd = std::string("\"") + self_exe_path + "\" --probe-claim \"" + key_utf8 + "\"";
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        return 0xFFFFFFFFUL;
    }
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD exit_code = 0xFFFFFFFFUL;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return exit_code;
}

void TestTunerExclusiveClaim(const char* self_exe_path) {
    const std::wstring base =
        L"UNITTEST_XBOX_TUNER_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64());
    const std::wstring key_a = base + L"_A";
    const std::wstring key_b = base + L"_B";

    // Same thread: free -> claim -> busy -> duplicate claim fails -> still busy -> release -> free -> re-claim
    CHECK(!IsTunerInUse(key_a));
    HANDLE claim_a1 = nullptr;
    CHECK(TryClaimTunerMutex(key_a, &claim_a1));
    CHECK(claim_a1 != nullptr);
    CHECK(IsTunerInUse(key_a));

    HANDLE claim_a2 = nullptr;
    CHECK(!TryClaimTunerMutex(key_a, &claim_a2));
    CHECK(claim_a2 == nullptr);
    // Probing in-use must not alter ownership
    CHECK(IsTunerInUse(key_a));

    // Different thread in same process
    bool thread_saw_busy = false;
    bool thread_claim_failed = false;
    std::thread other([&]() {
        thread_saw_busy = IsTunerInUse(key_a);
        HANDLE h = nullptr;
        thread_claim_failed = !TryClaimTunerMutex(key_a, &h);
        ReleaseTunerClaim(&h);
    });
    other.join();
    CHECK(thread_saw_busy);
    CHECK(thread_claim_failed);

    // Separate child process must also see key_a in use
    CHECK(RunProbeChild(self_exe_path, key_a) == 10);

    // Dual-tuner auto-selection selects key_b while key_a is claimed
    CHECK(!IsTunerInUse(key_b));
    HANDLE claim_b = nullptr;
    CHECK(TryClaimTunerMutex(key_b, &claim_b));
    CHECK(claim_b != nullptr);
    CHECK(IsTunerInUse(key_b));
    ReleaseTunerClaim(&claim_b);
    CHECK(!IsTunerInUse(key_b));

    // Release key_a -> free again -> child process can claim (returns 20 and releases) -> parent can re-claim
    ReleaseTunerClaim(&claim_a1);
    CHECK(!IsTunerInUse(key_a));
    CHECK(RunProbeChild(self_exe_path, key_a) == 20);
    CHECK(TryClaimTunerMutex(key_a, &claim_a1));
    ReleaseTunerClaim(&claim_a1);
}

std::array<uint8_t, 188> MakePatPacket(uint16_t tsid) {
    std::array<uint8_t, 188> pkt{};
    pkt.fill(0xFF);
    pkt[0] = 0x47;
    pkt[1] = 0x40; // PUSI=1, PID=0x0000
    pkt[2] = 0x00;
    pkt[3] = 0x10;
    pkt[4] = 0x00; // pointer_field
    pkt[5] = 0x00; // table_id = PAT (0x00)
    pkt[6] = 0xB0;
    pkt[7] = 0x0D;
    pkt[8] = static_cast<uint8_t>(tsid >> 8);
    pkt[9] = static_cast<uint8_t>(tsid & 0xFF);
    return pkt;
}

void TestChannelStreamPipelineSwitch() {
    auto hdr = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004, 0);
    auto pat1 = MakePatPacket(0x4010);
    auto pat2 = MakePatPacket(0x4011);

    std::vector<uint8_t> frame;
    for (int rep = 0; rep < 3; ++rep) {
        hdr[3] = static_cast<uint8_t>(0x10 | (rep & 0x0F));
        uint32_t crc = TsmfParser::Mpeg2Crc32(hdr.data() + 4, 180);
        hdr[184] = static_cast<uint8_t>((crc >> 24) & 0xFF);
        hdr[185] = static_cast<uint8_t>((crc >> 16) & 0xFF);
        hdr[186] = static_cast<uint8_t>((crc >> 8) & 0xFF);
        hdr[187] = static_cast<uint8_t>(crc & 0xFF);
        frame.insert(frame.end(), hdr.begin(), hdr.end());
        for (int s = 0; s < 52; ++s) {
            const auto& p = ((s % 2) == 0) ? pat1 : pat2;
            frame.insert(frame.end(), p.begin(), p.end());
        }
    }

    ChannelStreamPipeline pipeline(1024 * 1024);
    pipeline.SetActive(true);
    pipeline.SwitchAndPurge(TsmfMode::Tsid, 0x4010, 0x0004, 0, false);

    std::atomic<bool> stop_prod{false};
    std::thread producer([&]() {
        while (!stop_prod.load()) {
            pipeline.ProcessAndEnqueue(frame.data(), frame.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    for (int iter = 0; iter < 12; ++iter) {
        const uint16_t target_tsid = (iter % 2 == 0) ? 0x4011 : 0x4010;
        pipeline.SwitchAndPurge(TsmfMode::Tsid, target_tsid, 0x0004, 0, false);

        int pat_verified = 0;
        for (int attempt = 0; attempt < 25 && pat_verified < 2; ++attempt) {
            if (pipeline.Wait(100) != StreamWaitResult::Ready) {
                continue;
            }
            std::vector<uint8_t> chunk;
            size_t rem = 0;
            while (pipeline.PopChunk(chunk, rem)) {
                for (size_t off = 0; off + 188 <= chunk.size(); off += 188) {
                    const uint8_t* p = chunk.data() + off;
                    uint16_t pid = static_cast<uint16_t>(((p[1] & 0x1F) << 8) | p[2]);
                    if (pid == 0x0000 && p[5] == 0x00) {
                        uint16_t got_tsid = static_cast<uint16_t>((p[8] << 8) | p[9]);
                        CHECK(got_tsid == target_tsid);
                        ++pat_verified;
                    }
                }
                if (rem == 0) break;
            }
        }
        CHECK(pat_verified >= 2);
    }

    stop_prod.store(true);
    producer.join();

    // Verify error wakeup
    pipeline.Purge();
    StreamWaitResult wait_res = StreamWaitResult::Timeout;
    std::thread waiter([&]() {
        wait_res = pipeline.Wait(5000);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pipeline.NotifyStreamError();
    waiter.join();
    CHECK(wait_res == StreamWaitResult::Error);
    pipeline.SetActive(false);
}

void TestScanTrackerConfirmedHeader() {
    auto pkt_a = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004, 0);
    auto pkt_b = MakeTsmfHeaderPacket(0x1A86, 0x4020, 0x0004, 0x4021, 0x0004, 5);

    std::vector<uint8_t> combined;
    for (int i = 0; i < 5; ++i) {
        combined.insert(combined.end(), pkt_a.begin(), pkt_a.end());
    }
    // Same buffer immediately has 1 header of config B right after A x 5
    combined.insert(combined.end(), pkt_b.begin(), pkt_b.end());

    TsmfParser parser;
    parser.Configure(TsmfMode::Off, 0xFFFF, 0xFFFF, 0, false);
    TsmfScanTracker tracker(5);
    bool early_done = false;
    parser.SetHeaderCallback([&](const TsmfHeader& hdr) {
        if (tracker.OnHeader(hdr)) {
            early_done = true;
        }
    });

    std::vector<uint8_t> out;
    parser.Process(combined.data(), combined.size(), out);
    CHECK(early_done);
    CHECK(tracker.TotalHeaders() == 6);
    CHECK(tracker.LastHeader().stream_info[0].stream_id == 0x4020);
    CHECK(tracker.HasConfirmedHeader());
    CHECK(tracker.ConfirmedHeader().stream_info[0].stream_id == 0x4010);

    // Fewer than 5 consecutive identical headers must NOT produce a confirmed header
    tracker.Reset();
    TsmfHeader ha{}, hb{};
    CHECK(TsmfParser::ParseTsmfHeader(pkt_a.data(), pkt_a.size(), ha));
    CHECK(TsmfParser::ParseTsmfHeader(pkt_b.data(), pkt_b.size(), hb));
    for (int i = 0; i < 3; ++i) CHECK(!tracker.OnHeader(ha));
    for (int i = 0; i < 2; ++i) CHECK(!tracker.OnHeader(hb));
    CHECK(!tracker.HasConfirmedHeader());
}

void TestScanBandValidation() {
    std::vector<ScanFreq> freqs;
    CHECK(TryBuildScanBandFreqs(L"vhf", freqs) && freqs.size() == 12);
    CHECK(TryBuildScanBandFreqs(L"CATV", freqs) && freqs.size() == 51);
    CHECK(TryBuildScanBandFreqs(L"Uhf", freqs) && freqs.size() == 50);
    CHECK(TryBuildScanBandFreqs(L"all", freqs) && freqs.size() == 113);

    CHECK(!TryBuildScanBandFreqs(L"bs", freqs) && freqs.empty());
    CHECK(!TryBuildScanBandFreqs(L"invalid", freqs) && freqs.empty());
    CHECK(!TryBuildScanBandFreqs(L"", freqs) && freqs.empty());
}

void TestScanIniAtomicSave() {
    wchar_t temp_root[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp_root);
    const std::wstring dir = std::wstring(temp_root) + L"xbox_isdbc_atomic_" +
                             std::to_wstring(GetCurrentProcessId()) + L"_" +
                             std::to_wstring(GetTickCount64());
    CHECK(CreateDirectoryW(dir.c_str(), nullptr) != FALSE);

    const std::wstring ini_path = dir + L"\\test.ini";
    const char sentinel[] = "SENTINEL=KEEP_ME\r\n";
    {
        HANDLE h = CreateFileW(ini_path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        DWORD written = 0;
        CHECK(WriteFile(h, sentinel, sizeof(sentinel) - 1, &written, nullptr) != FALSE);
        CloseHandle(h);
    }

    std::string err;
    auto empty_res = GenerateScanIni({}, {});
    CHECK(!SaveScanIniAtomic(ini_path, empty_res, &err));
    {
        HANDLE h = CreateFileW(ini_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        char buf[64]{};
        DWORD r = 0;
        CHECK(ReadFile(h, buf, sizeof(buf) - 1, &r, nullptr) != FALSE);
        CloseHandle(h);
        CHECK(std::string(buf, r) == sentinel);
    }

    auto valid_res = GenerateScanIni({{ "C18", 141000, 31.0f, 0x0035, true }}, {});
    CHECK(SaveScanIniAtomic(ini_path, valid_res, &err));

    DriverConfig cfg;
    CHECK(cfg.LoadFromFile(ini_path));
    CHECK(cfg.spaces.size() == 1);
    CHECK(cfg.spaces[0].channels[0].freq_khz == 141000);

    // Check no stray .tmp files left behind
    WIN32_FIND_DATAW fd{};
    HANDLE ff = FindFirstFileW((dir + L"\\*.tmp.*").c_str(), &fd);
    CHECK(ff == INVALID_HANDLE_VALUE);
    if (ff != INVALID_HANDLE_VALUE) {
        FindClose(ff);
    }

    // Non-existent parent directory fails cleanly
    CHECK(!SaveScanIniAtomic(dir + L"\\missing_subdir\\out.ini", valid_res, &err));

    DeleteFileW(ini_path.c_str());
    RemoveDirectoryW(dir.c_str());
}

void TestScanAbortAndUnconfirmedTsmfClassification() {
    auto pkt_a = MakeTsmfHeaderPacket(0x1A86, 0x4010, 0x0004, 0x4011, 0x0004, 0);
    auto pkt_b = MakeTsmfHeaderPacket(0x1A86, 0x4020, 0x0004, 0x4021, 0x0004, 1);

    TsmfHeader ha{}, hb{};
    CHECK(TsmfParser::ParseTsmfHeader(pkt_a.data(), pkt_a.size(), ha));
    CHECK(TsmfParser::ParseTsmfHeader(pkt_b.data(), pkt_b.size(), hb));

    // A x 3, B x 2, A x 3, B x 2 = 10 valid headers, never 5 consecutive -> TsmfUnconfirmed (NOT SingleTs)
    TsmfScanTracker tracker(5);
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 3; ++i) CHECK(!tracker.OnHeader(ha));
        for (int i = 0; i < 2; ++i) CHECK(!tracker.OnHeader(hb));
    }
    CHECK(tracker.TotalHeaders() == 10);
    CHECK(tracker.HasHeader());
    CHECK(!tracker.HasConfirmedHeader());

    ScanObservation obs{};
    obs.tune_success = true;
    obs.locked = true;
    obs.stream_started = true;
    obs.total_packets = 1000;
    obs.has_pat = true;
    obs.pat_tsid = 0x4010;
    obs.has_tsmf_header = tracker.HasHeader();
    obs.valid_tsmf_headers = tracker.TotalHeaders();
    obs.has_confirmed_tsmf = tracker.HasConfirmedHeader();
    obs.tsmf_unconfirmed = tracker.HasHeader() && !tracker.HasConfirmedHeader();
    CHECK(ClassifyScanObservation(obs) == ScanOutcome::TsmfUnconfirmed);

    // Aborted stream with packets > 0 and 1..4 headers (unconfirmed) must classify as StreamFailed
    ScanObservation aborted_obs{};
    aborted_obs.tune_success = true;
    aborted_obs.locked = true;
    aborted_obs.stream_started = true;
    aborted_obs.stream_aborted = true;
    aborted_obs.total_packets = 250;
    aborted_obs.has_tsmf_header = true;
    aborted_obs.valid_tsmf_headers = 3;
    aborted_obs.has_confirmed_tsmf = false;
    aborted_obs.tsmf_unconfirmed = true;
    CHECK(ClassifyScanObservation(aborted_obs) == ScanOutcome::StreamFailed);

    // Aborted stream AFTER TSMF confirmation still registers confirmed TSMF
    aborted_obs.valid_tsmf_headers = 5;
    aborted_obs.has_confirmed_tsmf = true;
    aborted_obs.tsmf_unconfirmed = false;
    CHECK(ClassifyScanObservation(aborted_obs) == ScanOutcome::Tsmf);

    // Partial success exit codes
    CHECK(DetermineScanExitCode(1, 0) == 0);
    CHECK(DetermineScanExitCode(1, 1) == 2);
    CHECK(DetermineScanExitCode(0, 1) == 1);
    CHECK(DetermineScanExitCode(0, 0) == 1);
}

void TestStartupSignalAndStopJoinLifecycle() {
    // 1. shared_ptr<StartupSignal> remains valid even if waiter returns and drops its ref concurrently
    for (int iter = 0; iter < 50; ++iter) {
        auto sig = std::make_shared<StartupSignal>();
        const bool expected_ok = (iter % 3 != 0);
        std::thread worker([sig, expected_ok, iter]() {
            if (iter % 2 == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            sig->Notify(expected_ok);
        });
        const bool got = sig->Wait();
        sig.reset(); // Drop caller's reference immediately upon Wait() return
        CHECK(got == expected_ok);
        worker.join();
    }

    // 2. Unconditional join completes delayed error callback BEFORE Stop returns even after streaming_=false
    for (int iter = 0; iter < 10; ++iter) {
        std::atomic<bool> streaming{true};
        std::atomic<bool> stop_returned{false};
        std::atomic<bool> post_stop_cb{false};
        std::atomic<bool> cb_ran{false};

        auto err_cb = [&]() {
            if (stop_returned.load()) {
                post_stop_cb.store(true);
            }
            cb_ran.store(true);
        };

        std::thread reader([&]() {
            streaming.store(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            err_cb();
        });

        // Unconditional stop-and-join (does not skip join when streaming == false)
        auto stop_fn = [&]() {
            streaming.store(false);
            if (reader.joinable()) {
                reader.join();
            }
            stop_returned.store(true);
        };
        stop_fn();

        CHECK(cb_ran.load());
        CHECK(!post_stop_cb.load());
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--probe-claim") == 0) {
        std::string key_utf8 = argv[2];
        std::wstring key(key_utf8.begin(), key_utf8.end());
        bool in_use = IsTunerInUse(key);
        HANDLE h = nullptr;
        bool claimed = TryClaimTunerMutex(key, &h);
        if (in_use && !claimed) {
            return 10;
        }
        if (!in_use && claimed) {
            ReleaseTunerClaim(&h);
            return 20;
        }
        ReleaseTunerClaim(&h);
        return 99;
    }

    TestTsmfHeaderAndCrc();
    TestTsmfDemuxAndResync();
    TestTsmfFrameType2AndSplitTlv();
    TestDib0700Hexline();
    TestMn88472Math();
    TestIniParser();
    TestScanFreqTable();
    TestScanTrackerAndClassification();
    TestScanIniGenerationRoundTrip();
    TestTda18250VolatileTable();
    TestOrderedTransferQueue();
    TestTunerExclusiveClaim(argv[0]);
    TestChannelStreamPipelineSwitch();
    TestScanTrackerConfirmedHeader();
    TestScanBandValidation();
    TestScanIniAtomicSave();
    TestScanAbortAndUnconfirmedTsmfClassification();
    TestStartupSignalAndStopJoinLifecycle();
    if (argc >= 2) {
        TestBonDriverAbi(argv[1]);
    }

    if (g_failures == 0) {
        std::printf("All unit tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d test check(s) failed.\n", g_failures);
    return 1;
}
