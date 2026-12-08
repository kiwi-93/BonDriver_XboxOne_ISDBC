#include "core/dib0700.h"
#include "core/logger.h"
#include "core/scan_logic.h"
#include "core/tsmf_parser.h"
#include "core/usb_device.h"
#include "core/xbox_tuner.h"

#include <windows.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace xbox_isdbc;

std::wstring GetExeDir() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L".";
    std::wstring s(path, len);
    size_t slash = s.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"." : s.substr(0, slash);
}

std::vector<std::wstring> BuildFirmwareSearchDirs(const std::wstring& user_dir) {
    std::vector<std::wstring> dirs;
    if (!user_dir.empty()) dirs.push_back(user_dir);
    std::wstring exe_dir = GetExeDir();
    dirs.push_back(exe_dir);
    dirs.push_back(exe_dir + L"\\firmware");
    dirs.push_back(L".");
    dirs.push_back(L".\\firmware");
    return dirs;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool WriteAllBytes(HANDLE h, const uint8_t* data, size_t size, DWORD& out_err) {
    size_t offset = 0;
    while (offset < size) {
        const size_t rem = size - offset;
        const DWORD chunk = static_cast<DWORD>(rem > 0x100000U ? 0x100000U : rem);
        DWORD written = 0;
        if (!WriteFile(h, data + offset, chunk, &written, nullptr) || written == 0) {
            out_err = GetLastError();
            return false;
        }
        offset += written;
    }
    return true;
}

void PrintUsage() {
    std::printf(
        "Xbox One Digital TV Tuner (045E:02D5) ISDB-C CLI Tool\n\n"
        "Usage:\n"
        "  xbox-isdbc-scan.exe --list\n"
        "  xbox-isdbc-scan.exe --tune <freq_khz> [options]\n"
        "  xbox-isdbc-scan.exe --scan [options]\n\n"
        "Options:\n"
        "  --device <index>         Tuner device index (default: -1 = auto first free)\n"
        "  --firmware-dir <dir>     Directory containing .fw files\n"
        "  --tsid <hex|dec>         TSMF filter by TSID (e.g. 0x4010)\n"
        "  --onid <hex|dec>         TSMF filter by ONID (optional, e.g. 0x0004)\n"
        "  --rel <1..15>            TSMF filter by 1-based relative TS number\n"
        "  --tlv                    Reassemble ISDB-C Split-TLV (BS4K) to raw 0x7F ARIB MMT/TLV\n"
        "  --seconds <N>            Stream capture duration for --tune (default: 3)\n"
        "  --dump <out.ts>          Write captured TS packets to file\n"
        "  --band <catv|uhf|vhf|all> Scan band for --scan (default: all)\n"
        "  --timeout <ms>           Lock timeout in ms (default: 1500)\n"
        "  --out <file.ini>         Output INI path for --scan (default: BonDriver_XboxOne_ISDBC.ini)\n"
        "  --verbose                Enable debug logging\n");
}

struct TsStats {
    uint64_t total_packets = 0;
    uint64_t sync_ok = 0;
    uint64_t tei_count = 0;
    uint64_t cc_errors = 0;
    std::array<int8_t, 8192> last_cc;
    uint16_t pat_tsid = 0xFFFF;
    bool has_pat = false;

    TsStats() { last_cc.fill(-1); }

    void Feed(const uint8_t* data, size_t len) {
        for (size_t off = 0; off + 188 <= len; off += 188) {
            const uint8_t* p = data + off;
            ++total_packets;
            if (p[0] != 0x47) continue;
            ++sync_ok;

            if (p[1] & 0x80) {
                ++tei_count;
                continue;
            }

            uint16_t pid = static_cast<uint16_t>(((p[1] & 0x1F) << 8) | p[2]);
            uint8_t afc = (p[3] >> 4) & 0x03;
            uint8_t cc = p[3] & 0x0F;

            if (pid != 0x1FFF && (afc & 0x01) != 0) {
                if (last_cc[pid] >= 0) {
                    uint8_t expected = static_cast<uint8_t>((last_cc[pid] + 1) & 0x0F);
                    if (cc != expected) {
                        ++cc_errors;
                    }
                }
                last_cc[pid] = static_cast<int8_t>(cc);
            }

            // Minimal PAT TSID extraction (PID 0, PUSI=1)
            if (pid == 0x0000 && !has_pat && (p[1] & 0x40) && (afc == 1 || afc == 3)) {
                size_t pos = 4;
                if (afc == 3) {
                    uint8_t aflen = p[4];
                    pos = 5 + aflen;
                }
                if (pos < 188) {
                    uint8_t ptr_field = p[pos];
                    pos += 1 + ptr_field;
                    if (pos + 8 <= 188 && p[pos] == 0x00) { // table_id == 0x00 (PAT)
                        pat_tsid = static_cast<uint16_t>((p[pos + 3] << 8) | p[pos + 4]);
                        has_pat = true;
                    }
                }
            }
        }
    }
};

struct TlvStats {
    uint64_t total_packets = 0;
    uint64_t total_bytes = 0;
    uint64_t ipv4 = 0;
    uint64_t ipv6 = 0;
    uint64_t compressed_ip = 0;
    uint64_t si = 0;
    uint64_t null_pkts = 0;
    uint64_t sync_errors = 0;
    std::vector<uint8_t> buf;

    void Feed(const uint8_t* data, size_t len) {
        if (!data || len == 0) return;
        buf.insert(buf.end(), data, data + len);
        size_t pos = 0;
        while (buf.size() - pos >= 4) {
            uint8_t sync = buf[pos];
            uint8_t typ = buf[pos + 1];
            bool valid_type = (typ == 0x01 || typ == 0x02 || typ == 0x03 || typ == 0xFE || typ == 0xFF);
            if (sync != 0x7F || !valid_type) {
                ++sync_errors;
                ++pos;
                continue;
            }
            uint16_t plen = static_cast<uint16_t>((buf[pos + 2] << 8) | buf[pos + 3]);
            size_t total = 4U + static_cast<size_t>(plen);
            if (buf.size() - pos < total) {
                break;
            }
            ++total_packets;
            total_bytes += total;
            switch (typ) {
                case 0x01: ++ipv4; break;
                case 0x02: ++ipv6; break;
                case 0x03: ++compressed_ip; break;
                case 0xFE: ++si; break;
                case 0xFF: ++null_pkts; break;
                default: break;
            }
            pos += total;
        }
        if (pos > 0) {
            buf.erase(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(pos));
        }
    }
};

void PrintTsmfInfo(const TsmfHeader& hdr) {
    std::array<int, 16> slot_counts{};
    for (uint8_t s : hdr.relative_stream_number) {
        if (s < 16) slot_counts[s]++;
    }

    std::printf("  TSMF detected (frame_type=%u, version=%u, emergency=%u):\n",
                hdr.frame_type, hdr.version_number, hdr.emergency_indicator);
    for (int i = 0; i < 15; ++i) {
        const auto& si = hdr.stream_info[static_cast<size_t>(i)];
        if (si.stream_status == 0 && slot_counts[static_cast<size_t>(i + 1)] == 0) {
            continue;
        }
        std::printf("    RelTS=%2d  status=%u  type=%-3s  TSID=0x%04X (%5u)  ONID=0x%04X (%5u)  rx=%u  slots=%2d\n",
                    i + 1, si.stream_status,
                    si.ts_type != 0 ? "TS" : "TLV",
                    si.stream_id, si.stream_id,
                    si.original_network_id, si.original_network_id,
                    si.receive_status,
                    slot_counts[static_cast<size_t>(i + 1)]);
    }
}

int CmdList() {
    auto devs = EnumerateXboxTunerDevices(true);
    std::printf("Found %zu Xbox One Digital TV Tuner device(s) (045E:02D5):\n", devs.size());
    for (size_t i = 0; i < devs.size(); ++i) {
        const auto& d = devs[i];
        bool in_use = d.is_winusb ? IsTunerInUse(d.instance_id) : false;
        std::printf("\n[%zu] %s\n", i, WideToUtf8(d.device_desc).c_str());
        std::printf("    InstanceID : %s\n", WideToUtf8(d.instance_id).c_str());
        std::printf("    Driver     : %s (%s)\n",
                    d.service_name.empty() ? "(none)" : WideToUtf8(d.service_name).c_str(),
                    d.is_winusb ? "WinUSB OK" : "Needs WinUSB");
        if (d.is_winusb) {
            std::printf("    Path       : %s\n", WideToUtf8(d.interface_path).c_str());
            std::printf("    InUse      : %s\n", in_use ? "YES" : "NO");
            if (!in_use && !d.interface_path.empty()) {
                UsbDevice usb;
                if (usb.Open(d.interface_path)) {
                    Dib0700 dib(usb);
                    uint32_t hw = 0, rom = 0, fw = 0, typ = 0;
                    if (dib.GetVersion(&hw, &rom, &fw, &typ)) {
                        std::printf("    DiB0700    : WARM (hw=0x%08X rom=%u fw=0x%08X type=%u)\n",
                                    hw, rom, fw, typ);
                    } else {
                        std::printf("    DiB0700    : COLD (firmware not yet loaded)\n");
                    }
                }
            }
        }
    }
    if (devs.empty()) {
        std::printf("  (No device connected. Plug in Xbox One Digital TV Tuner and ensure WinUSB is installed.)\n");
    }
    return 0;
}

int CmdTune(uint32_t freq_khz, int device_index, const std::wstring& fw_dir,
            TsmfMode mode, uint16_t tsid, uint16_t onid, uint8_t rel_ts,
            int seconds, uint32_t timeout_ms, const std::wstring& dump_path) {
    XboxTuner tuner;
    if (!tuner.Open(BuildFirmwareSearchDirs(fw_dir),
                    L"dvb-usb-dib0700-1.20.fw", L"dvb-demod-mn88472-02.fw",
                    device_index)) {
        std::fprintf(stderr, "Error: Failed to open Xbox One Digital TV Tuner.\n");
        return 1;
    }

    auto res = tuner.TuneIsdbC(freq_khz * 1000U, timeout_ms);
    if (!res.success) {
        std::fprintf(stderr, "Error: Hardware tune failed.\n");
        return 1;
    }

    std::printf("--- %u kHz (%.3f MHz) ISDB-C ---\n", freq_khz, freq_khz / 1000.0);
    std::printf("  Locked   : %s (%u ms)\n", res.locked ? "YES" : "NO", res.lock_time_ms);
    std::printf("  CNR      : %.2f dB\n", res.status.cnr_db);
    std::printf("  Strength : %u\n", res.status.strength);
    std::printf("  Blocks   : err=%u / total=%u\n", res.status.block_error, res.status.block_count);

    if (!res.locked) {
        return 2;
    }

    HANDLE dump_file = INVALID_HANDLE_VALUE;
    if (!dump_path.empty()) {
        dump_file = CreateFileW(dump_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (dump_file == INVALID_HANDLE_VALUE) {
            std::fprintf(stderr, "Error: Failed to create dump file '%s' (err=%lu).\n",
                         WideToUtf8(dump_path).c_str(), GetLastError());
            return 1;
        }
    }

    TsmfParser tsmf_inspect;
    tsmf_inspect.Configure(TsmfMode::Off, 0xFFFF, 0xFFFF, 0, false);
    TsmfParser tsmf_filter;
    tsmf_filter.Configure(mode, tsid, onid, rel_ts, false);

    TsStats stats;
    TlvStats tlv_stats;
    std::mutex mtx;
    std::atomic<bool> collecting{false};
    std::atomic<bool> dump_write_failed{false};
    DWORD dump_err = 0;
    std::atomic<bool> stream_failed{false};
    DWORD stream_err = 0;
    uint64_t raw_packets_seen = 0;
    std::vector<uint8_t> raw_packets;
    std::vector<uint8_t> out_packets;

    if (!tuner.StartStream(
            [&](const uint8_t* data, size_t size) {
                if (!collecting.load()) {
                    return;
                }
                std::lock_guard<std::mutex> lock(mtx);
                raw_packets.clear();
                tsmf_inspect.Process(data, size, raw_packets);
                raw_packets_seen += raw_packets.size() / TsmfParser::kTsPacketSize;

                if (mode == TsmfMode::Off) {
                    if (!raw_packets.empty()) {
                        stats.Feed(raw_packets.data(), raw_packets.size());
                        if (dump_file != INVALID_HANDLE_VALUE && !dump_write_failed.load()) {
                            DWORD err = 0;
                            if (!WriteAllBytes(dump_file, raw_packets.data(), raw_packets.size(), err)) {
                                dump_err = err;
                                dump_write_failed.store(true);
                            }
                        }
                    }
                } else {
                    out_packets.clear();
                    tsmf_filter.Process(data, size, out_packets);
                    if (!out_packets.empty()) {
                        if (tsmf_filter.IsOutputtingTlv()) {
                            tlv_stats.Feed(out_packets.data(), out_packets.size());
                        } else {
                            stats.Feed(out_packets.data(), out_packets.size());
                        }
                        if (dump_file != INVALID_HANDLE_VALUE && !dump_write_failed.load()) {
                            DWORD err = 0;
                            if (!WriteAllBytes(dump_file, out_packets.data(), out_packets.size(), err)) {
                                dump_err = err;
                                dump_write_failed.store(true);
                            }
                        }
                    }
                }
            },
            32768,
            16,
            [&](uint32_t err) {
                stream_err = err;
                stream_failed.store(true);
            })) {
        if (dump_file != INVALID_HANDLE_VALUE) CloseHandle(dump_file);
        std::fprintf(stderr, "Error: Failed to start TS streaming.\n");
        return 1;
    }

    Sleep(150);
    collecting.store(true);
    for (int elapsed_ms = 0; elapsed_ms < seconds * 1000 && !stream_failed.load() && !dump_write_failed.load(); elapsed_ms += 50) {
        Sleep(50);
    }
    DemodStatus end_st{};
    if (!stream_failed.load() && tuner.ReadStatus(end_st)) {
        std::printf("  EndStatus: CNR=%.2f dB, strength=%u, err=%u / total=%u\n",
                    end_st.cnr_db, end_st.strength, end_st.block_error, end_st.block_count);
    }
    tuner.StopStream();

    if (dump_file != INVALID_HANDLE_VALUE) {
        if (!FlushFileBuffers(dump_file) && !dump_write_failed.load()) {
            dump_err = GetLastError();
            dump_write_failed.store(true);
        }
        CloseHandle(dump_file);
    }

    if (tsmf_filter.IsOutputtingTlv() || mode == TsmfMode::Tlv) {
        std::printf("  TLV Pkts : %llu (%llu bytes, compIP=%llu, IPv6=%llu, SI=%llu, Null=%llu, syncErr=%llu)\n",
                    static_cast<unsigned long long>(tlv_stats.total_packets),
                    static_cast<unsigned long long>(tlv_stats.total_bytes),
                    static_cast<unsigned long long>(tlv_stats.compressed_ip),
                    static_cast<unsigned long long>(tlv_stats.ipv6),
                    static_cast<unsigned long long>(tlv_stats.si),
                    static_cast<unsigned long long>(tlv_stats.null_pkts),
                    static_cast<unsigned long long>(tlv_stats.sync_errors));
    } else {
        double sync_pct = stats.total_packets > 0
            ? (100.0 * static_cast<double>(stats.sync_ok) / static_cast<double>(stats.total_packets))
            : 0.0;
        std::printf("  Packets  : %llu (sync %.1f%%, CC errors %llu, TEI %llu)\n",
                    static_cast<unsigned long long>(stats.total_packets),
                    sync_pct,
                    static_cast<unsigned long long>(stats.cc_errors),
                    static_cast<unsigned long long>(stats.tei_count));
        if (stats.has_pat) {
            std::printf("  PAT TSID : 0x%04X (%u)\n", stats.pat_tsid, stats.pat_tsid);
        }
    }

    if (tsmf_inspect.HasValidHeader()) {
        PrintTsmfInfo(tsmf_inspect.GetLastHeader());
    } else {
        std::printf("  TSMF     : Not present (single TS carrier)\n");
        if (mode != TsmfMode::Off && stats.total_packets == 0 && raw_packets_seen > 0) {
            std::fprintf(stderr,
                         "Note: %u kHz is a single-TS carrier without TSMF headers. "
                         "Omit --tsid/--rel (or use TSMFMode = OFF in INI).\n",
                         freq_khz);
        }
    }

    if (dump_write_failed.load()) {
        std::fprintf(stderr, "Error: Failed writing dump file '%s' (err=%lu).\n",
                     WideToUtf8(dump_path).c_str(), dump_err);
        return 1;
    }
    if (stream_failed.load()) {
        std::fprintf(stderr, "Error: USB bulk IN streaming failed (err=%lu).\n", stream_err);
        return 1;
    }

    return 0;
}

int CmdScan(const std::wstring& band, int device_index, const std::wstring& fw_dir,
            uint32_t timeout_ms, const std::wstring& out_ini) {
    std::vector<ScanFreq> freqs;
    if (!TryBuildScanBandFreqs(band, freqs)) {
        std::fprintf(stderr, "Error: Invalid --band '%s'. Valid values: vhf, catv, uhf, all.\n",
                     WideToUtf8(band).c_str());
        return 1;
    }

    XboxTuner tuner;
    if (!tuner.Open(BuildFirmwareSearchDirs(fw_dir),
                    L"dvb-usb-dib0700-1.20.fw", L"dvb-demod-mn88472-02.fw",
                    device_index)) {
        std::fprintf(stderr, "Error: Failed to open Xbox One Digital TV Tuner.\n");
        return 1;
    }

    std::vector<FoundSingle> singles;
    std::vector<FoundTsmf> tsmfs;
    size_t unverified_count = 0;

    std::printf("Scanning %zu frequencies (band=%s, timeout=%u ms)...\n",
                freqs.size(), WideToUtf8(band).c_str(), timeout_ms);
    const ULONGLONG scan_t0 = GetTickCount64();

    for (const auto& f : freqs) {
        auto res = tuner.TuneIsdbC(f.freq_khz * 1000U, timeout_ms);
        ScanObservation obs{};
        obs.tune_success = res.success;
        obs.locked = res.locked;

        if (!res.success || !res.locked) {
            if (!res.success) {
                ++unverified_count;
                std::printf("  %-6s %6u kHz : tune error\n", f.label.c_str(), f.freq_khz);
            } else {
                std::printf("  %-6s %6u kHz : no lock\n", f.label.c_str(), f.freq_khz);
            }
            continue;
        }

        TsmfParser parser;
        parser.Configure(TsmfMode::Off, 0xFFFF, 0xFFFF, 0, false);
        TsmfScanTracker tracker(TsmfScanTracker::kDefaultStableThreshold);
        TsStats stats;
        std::mutex mtx;
        std::condition_variable cv;
        std::atomic<bool> collecting{false};
        bool early_done = false;
        bool stream_aborted = false;
        std::vector<uint8_t> pkts;

        parser.SetHeaderCallback([&](const TsmfHeader& hdr) {
            if (tracker.OnHeader(hdr) && !early_done) {
                early_done = true;
                cv.notify_one();
            }
        });

        uint64_t collect_ms = 0;
        if (tuner.StartStream(
                [&](const uint8_t* data, size_t size) {
                    if (!collecting.load()) {
                        return;
                    }
                    std::lock_guard<std::mutex> lock(mtx);
                    pkts.clear();
                    parser.Process(data, size, pkts);
                    if (!pkts.empty()) {
                        stats.Feed(pkts.data(), pkts.size());
                    }
                },
                32768,
                16,
                [&](uint32_t) {
                    std::lock_guard<std::mutex> lock(mtx);
                    stream_aborted = true;
                    cv.notify_one();
                })) {
            obs.stream_started = true;
            Sleep(250);
            const ULONGLONG collect_t0 = GetTickCount64();
            collecting.store(true);
            {
                std::unique_lock<std::mutex> lock(mtx);
                cv.wait_for(lock, std::chrono::milliseconds(1200),
                            [&]() { return early_done || stream_aborted; });
            }
            collect_ms = GetTickCount64() - collect_t0;

            bool aborted_before_stop = false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                aborted_before_stop = stream_aborted;
            }
            DemodStatus settled{};
            if (!aborted_before_stop && tuner.ReadStatus(settled) && settled.cnr_db > 0.0f) {
                res.status = settled;
            }
            tuner.StopStream();
        }

        // StopStream() has joined the reader thread, so stats, tracker, and stream_aborted are safe to read.
        XBOX_LOG_DBG("scan", "%s %u kHz: lock=%u ms, collect=%llu ms, early=%d, aborted=%d, hdrs=%llu, pkts=%llu",
                     f.label.c_str(), f.freq_khz, res.lock_time_ms,
                     static_cast<unsigned long long>(collect_ms),
                     early_done ? 1 : 0,
                     stream_aborted ? 1 : 0,
                     static_cast<unsigned long long>(tracker.TotalHeaders()),
                     static_cast<unsigned long long>(stats.total_packets));

        obs.stream_aborted = stream_aborted;
        obs.total_packets = stats.total_packets;
        obs.has_pat = stats.has_pat;
        obs.pat_tsid = stats.pat_tsid;
        obs.has_tsmf_header = tracker.HasHeader();
        obs.valid_tsmf_headers = tracker.TotalHeaders();
        obs.has_confirmed_tsmf = tracker.HasConfirmedHeader();
        obs.tsmf_unconfirmed = tracker.HasHeader() && !tracker.HasConfirmedHeader();
        if (tracker.HasConfirmedHeader()) {
            obs.last_tsmf_header = tracker.ConfirmedHeader();
        } else if (tracker.HasHeader()) {
            obs.last_tsmf_header = tracker.LastHeader();
        }

        switch (ClassifyScanObservation(obs, TsmfScanTracker::kDefaultStableThreshold)) {
            case ScanOutcome::StreamFailed:
                ++unverified_count;
                std::printf("  %-6s %6u kHz : LOCK (CNR=%.1f dB, stream failed)\n",
                            f.label.c_str(), f.freq_khz, res.status.cnr_db);
                break;

            case ScanOutcome::NoData:
                ++unverified_count;
                std::printf("  %-6s %6u kHz : LOCK (CNR=%.1f dB, no TS data received)\n",
                            f.label.c_str(), f.freq_khz, res.status.cnr_db);
                break;

            case ScanOutcome::TsmfUnconfirmed:
                ++unverified_count;
                std::printf("  %-6s %6u kHz : LOCK (CNR=%.1f dB, TSMF not stabilized (%llu hdrs), unverified)\n",
                            f.label.c_str(), f.freq_khz, res.status.cnr_db,
                            static_cast<unsigned long long>(obs.valid_tsmf_headers));
                break;

            case ScanOutcome::Tsmf: {
                const TsmfHeader& hdr = obs.last_tsmf_header;
                bool has_tlv = false;
                for (int i = 0; i < 15; ++i) {
                    const auto& si = hdr.stream_info[static_cast<size_t>(i)];
                    if (si.stream_status != 0 && si.ts_type == 0) {
                        has_tlv = true;
                        break;
                    }
                }
                std::printf("  %-6s %6u kHz : LOCK (CNR=%.1f dB, %s)\n",
                            f.label.c_str(), f.freq_khz, res.status.cnr_db,
                            has_tlv ? "TSMF-TLV" : "TSMF");
                PrintTsmfInfo(hdr);
                for (int i = 0; i < 15; ++i) {
                    const auto& si = hdr.stream_info[static_cast<size_t>(i)];
                    if (si.stream_status != 0) {
                        tsmfs.push_back({
                            f.label, f.freq_khz, res.status.cnr_db,
                            static_cast<uint8_t>(i + 1), si.stream_id, si.original_network_id, si.ts_type
                        });
                    }
                }
                break;
            }

            case ScanOutcome::SingleTs:
            default:
                std::printf("  %-6s %6u kHz : LOCK (CNR=%.1f dB, Single TS%s",
                            f.label.c_str(), f.freq_khz, res.status.cnr_db,
                            obs.has_pat ? "" : ")");
                if (obs.has_pat) {
                    std::printf(", TSID=0x%04X)", obs.pat_tsid);
                }
                std::printf("\n");
                singles.push_back({ f.label, f.freq_khz, res.status.cnr_db, obs.pat_tsid, obs.has_pat });
                break;
        }
    }

    auto ini_res = GenerateScanIni(singles, tsmfs);
    const double elapsed_s = static_cast<double>(GetTickCount64() - scan_t0) / 1000.0;
    const size_t total_channels =
        ini_res.single_count + ini_res.tsmf_ts_count + ini_res.tsmf_tlv_count;

    if (total_channels == 0) {
        std::fprintf(stderr, "\nError: No verified channels found (0 channels); existing INI was left untouched.\n");
        return 1;
    }

    std::string save_err;
    if (!SaveScanIniAtomic(out_ini, ini_res, &save_err)) {
        std::fprintf(stderr, "\nError: Failed to save INI '%s': %s\n",
                     WideToUtf8(out_ini).c_str(), save_err.c_str());
        return 1;
    }

    std::printf("\nSaved INI to %s (%zu single-TS, %zu TSMF-TS, %zu TSMF-TLV, %zu unverified, %.1fs)\n",
                WideToUtf8(out_ini).c_str(),
                ini_res.single_count, ini_res.tsmf_ts_count, ini_res.tsmf_tlv_count,
                unverified_count, elapsed_s);

    const int exit_code = DetermineScanExitCode(total_channels, unverified_count);
    if (exit_code == 2) {
        std::fprintf(stderr, "Warning: %zu locked frequency(ies) could not be verified.\n", unverified_count);
    }

    return exit_code;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);

    auto& logger = xbox_isdbc::Logger::Instance();
    logger.SetDebugOutput(false);
    logger.SetLevel(xbox_isdbc::LogLevel::Warn);
    logger.SetCallback([](xbox_isdbc::LogLevel, const std::string& line) {
        std::fprintf(stderr, "%s\n", line.c_str());
    });

    if (argc < 2) {
        PrintUsage();
        return 1;
    }

    bool do_list = false;
    bool do_tune = false;
    bool do_scan = false;
    uint32_t freq_khz = 0;
    int device_index = -1;
    std::wstring fw_dir;
    std::wstring dump_path;
    std::wstring band = L"all";
    std::wstring out_ini = L"BonDriver_XboxOne_ISDBC.ini";
    TsmfMode tsmf_mode = TsmfMode::Off;
    uint16_t tsid = 0xFFFF;
    uint16_t onid = 0xFFFF;
    uint8_t rel_ts = 0;
    int seconds = 3;
    uint32_t timeout_ms = 0;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--list") {
            do_list = true;
        } else if (arg == L"--tune" && i + 1 < argc) {
            do_tune = true;
            freq_khz = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 0));
        } else if (arg == L"--scan") {
            do_scan = true;
        } else if (arg == L"--device" && i + 1 < argc) {
            device_index = static_cast<int>(std::wcstol(argv[++i], nullptr, 0));
        } else if (arg == L"--firmware-dir" && i + 1 < argc) {
            fw_dir = argv[++i];
        } else if (arg == L"--tsid" && i + 1 < argc) {
            tsid = static_cast<uint16_t>(std::wcstoul(argv[++i], nullptr, 0) & 0xFFFF);
            if (tsmf_mode != TsmfMode::Tlv) {
                tsmf_mode = TsmfMode::Tsid;
            }
        } else if (arg == L"--onid" && i + 1 < argc) {
            onid = static_cast<uint16_t>(std::wcstoul(argv[++i], nullptr, 0) & 0xFFFF);
        } else if (arg == L"--rel" && i + 1 < argc) {
            rel_ts = static_cast<uint8_t>(std::wcstoul(argv[++i], nullptr, 0) & 0xFF);
            if (tsmf_mode != TsmfMode::Tlv) {
                tsmf_mode = TsmfMode::Relative;
            }
        } else if (arg == L"--tlv") {
            tsmf_mode = TsmfMode::Tlv;
        } else if (arg == L"--seconds" && i + 1 < argc) {
            seconds = static_cast<int>(std::wcstol(argv[++i], nullptr, 0));
            if (seconds < 1) seconds = 1;
        } else if (arg == L"--dump" && i + 1 < argc) {
            dump_path = argv[++i];
        } else if (arg == L"--band" && i + 1 < argc) {
            band = argv[++i];
        } else if (arg == L"--timeout" && i + 1 < argc) {
            timeout_ms = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 0));
        } else if (arg == L"--out" && i + 1 < argc) {
            out_ini = argv[++i];
        } else if (arg == L"--verbose" || arg == L"-v") {
            logger.SetLevel(xbox_isdbc::LogLevel::Debug);
        } else {
            PrintUsage();
            return 1;
        }
    }

    if (do_list) {
        return CmdList();
    }
    if (do_tune) {
        if (freq_khz == 0) {
            std::fprintf(stderr, "Error: Invalid frequency for --tune\n");
            return 1;
        }
        return CmdTune(freq_khz, device_index, fw_dir, tsmf_mode, tsid, onid, rel_ts,
                       seconds, timeout_ms > 0 ? timeout_ms : 1500U, dump_path);
    }
    if (do_scan) {
        return CmdScan(band, device_index, fw_dir, timeout_ms > 0 ? timeout_ms : 1500U, out_ini);
    }

    PrintUsage();
    return 1;
}
