#include "core/scan_logic.h"

#include <windows.h>
#include <cstdio>

namespace xbox_isdbc {

namespace {

void AppendTsmfSpace(std::string& ini, int& space_idx, const char* space_name,
                     const char* tsmf_mode_str, const std::vector<FoundTsmf>& items) {
    if (items.empty()) {
        return;
    }
    char hdr_buf[64];
    std::snprintf(hdr_buf, sizeof(hdr_buf), "[TuningSpace%02d]\r\n", space_idx++);
    ini += hdr_buf;
    ini += "Name = ";
    ini += space_name;
    ini += "\r\n";
    ini += "TSMFMode = ";
    ini += tsmf_mode_str;
    ini += "\r\n";
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& t = items[i];
        char line[200];
        std::snprintf(line, sizeof(line),
                      "CH%03zu = %s-TS%u (0x%04X), %u, 0x%04X, 0x%04X, %u\r\n",
                      i, t.label.c_str(), t.rel_ts, t.tsid,
                      t.freq_khz, t.tsid, t.onid, t.rel_ts);
        ini += line;
    }
    ini += "\r\n";
}

} // namespace

std::vector<ScanFreq> BuildVhfFreqs() {
    static constexpr uint32_t kVhfKhz[12] = {
        93000, 99000, 105000, 173000, 179000, 185000,
        191000, 195000, 201000, 207000, 213000, 219000
    };
    std::vector<ScanFreq> list;
    list.reserve(12);
    for (int i = 0; i < 12; ++i) {
        list.push_back({ "VHF" + std::to_string(i + 1), kVhfKhz[i] });
    }
    return list;
}

std::vector<ScanFreq> BuildCatvFreqs() {
    // Japanese CATV ISDB-C: C13..C21 (111..159 MHz), C22 (167 MHz), C23..C63 (225..465 MHz)
    std::vector<ScanFreq> list;
    list.reserve(51);
    for (int c = 13; c <= 21; ++c) {
        list.push_back({ "C" + std::to_string(c), 111000U + static_cast<uint32_t>(c - 13) * 6000U });
    }
    list.push_back({ "C22", 167000U });
    for (int c = 23; c <= 63; ++c) {
        list.push_back({ "C" + std::to_string(c), 225000U + static_cast<uint32_t>(c - 23) * 6000U });
    }
    return list;
}

std::vector<ScanFreq> BuildUhfFreqs() {
    std::vector<ScanFreq> list;
    list.reserve(50);
    for (int c = 13; c <= 62; ++c) {
        list.push_back({ "UHF" + std::to_string(c), 473000U + static_cast<uint32_t>(c - 13) * 6000U });
    }
    return list;
}

bool TryBuildScanBandFreqs(const std::wstring& band, std::vector<ScanFreq>& out_freqs) {
    out_freqs.clear();
    if (_wcsicmp(band.c_str(), L"vhf") == 0) {
        out_freqs = BuildVhfFreqs();
        return true;
    }
    if (_wcsicmp(band.c_str(), L"catv") == 0) {
        out_freqs = BuildCatvFreqs();
        return true;
    }
    if (_wcsicmp(band.c_str(), L"uhf") == 0) {
        out_freqs = BuildUhfFreqs();
        return true;
    }
    if (_wcsicmp(band.c_str(), L"all") == 0) {
        out_freqs = BuildVhfFreqs();
        auto catv = BuildCatvFreqs();
        auto uhf = BuildUhfFreqs();
        out_freqs.insert(out_freqs.end(), catv.begin(), catv.end());
        out_freqs.insert(out_freqs.end(), uhf.begin(), uhf.end());
        return true;
    }
    return false;
}

std::vector<ScanFreq> BuildScanBandFreqs(const std::wstring& band) {
    std::vector<ScanFreq> freqs;
    TryBuildScanBandFreqs(band, freqs);
    return freqs;
}

bool TsmfHeaderConfigEquals(const TsmfHeader& a, const TsmfHeader& b) {
    if (a.frame_type != b.frame_type || a.version_number != b.version_number) {
        return false;
    }
    for (size_t i = 0; i < a.stream_info.size(); ++i) {
        const auto& sa = a.stream_info[i];
        const auto& sb = b.stream_info[i];
        if (sa.stream_status != sb.stream_status) {
            return false;
        }
        if (sa.stream_status != 0) {
            if (sa.stream_id != sb.stream_id ||
                sa.original_network_id != sb.original_network_id ||
                sa.ts_type != sb.ts_type) {
                return false;
            }
        }
    }
    return true;
}

TsmfScanTracker::TsmfScanTracker(uint64_t stable_threshold)
    : stable_threshold_(stable_threshold > 0 ? stable_threshold : 1) {
}

void TsmfScanTracker::Reset() {
    total_headers_ = 0;
    stable_count_ = 0;
    has_last_ = false;
    config_changed_ = false;
    last_header_ = TsmfHeader{};
    has_confirmed_ = false;
    confirmed_header_ = TsmfHeader{};
}

bool TsmfScanTracker::OnHeader(const TsmfHeader& hdr) {
    ++total_headers_;
    if (has_last_ && TsmfHeaderConfigEquals(last_header_, hdr)) {
        ++stable_count_;
    } else {
        if (has_last_) {
            config_changed_ = true;
        }
        stable_count_ = 1;
    }
    last_header_ = hdr;
    has_last_ = true;
    if (stable_count_ >= stable_threshold_) {
        confirmed_header_ = hdr;
        has_confirmed_ = true;
    }
    return IsStableReady();
}

ScanOutcome ClassifyScanObservation(const ScanObservation& obs, uint64_t min_tsmf_headers) {
    if (!obs.tune_success) {
        return ScanOutcome::TuneError;
    }
    if (!obs.locked) {
        return ScanOutcome::NoLock;
    }
    if (!obs.stream_started) {
        return ScanOutcome::StreamFailed;
    }
    if (obs.has_confirmed_tsmf) {
        return ScanOutcome::Tsmf;
    }
    if (obs.stream_aborted) {
        return ScanOutcome::StreamFailed;
    }
    if (obs.total_packets == 0) {
        return ScanOutcome::NoData;
    }
    if (obs.has_tsmf_header) {
        if (!obs.tsmf_unconfirmed && obs.valid_tsmf_headers >= min_tsmf_headers) {
            return ScanOutcome::Tsmf;
        }
        return ScanOutcome::TsmfUnconfirmed;
    }
    return ScanOutcome::SingleTs;
}

int DetermineScanExitCode(size_t total_channels, size_t unverified_count) {
    if (total_channels == 0) {
        return 1;
    }
    if (unverified_count > 0) {
        return 2;
    }
    return 0;
}

TuningSpaceBucket ClassifyTsmfSpace(uint16_t onid, uint8_t ts_type) {
    if (ts_type == 0) {
        if (onid == 0x000B) {
            return TuningSpaceBucket::Bs4k;
        }
        if (onid == 0x000C) {
            return TuningSpaceBucket::Cs4k;
        }
        return TuningSpaceBucket::Catv4kTlv;
    }
    if (onid == 0x0004) {
        return TuningSpaceBucket::Bs;
    }
    if (onid >= 0x7E00 && onid <= 0x7FFF) {
        return TuningSpaceBucket::Terrestrial;
    }
    return TuningSpaceBucket::CatvTsmf;
}

ScanIniResult GenerateScanIni(const std::vector<FoundSingle>& singles,
                              const std::vector<FoundTsmf>& tsmfs) {
    ScanIniResult result;
    result.single_count = singles.size();

    std::string& ini = result.content;
    ini += "# Generated by xbox-isdbc-scan.exe\r\n\r\n";
    ini += "[General]\r\n";
    ini += "TunerName = Xbox One Digital TV Tuner (ISDB-C)\r\n";
    ini += "DeviceIndex = -1\r\n";
    ini += "LockTimeoutMs = 1500\r\n";
    ini += "DeleteNullPackets = 0\r\n";
    ini += "BufferSizeKB = 4096\r\n\r\n";

    std::vector<FoundTsmf> terr_tsmfs;
    std::vector<FoundTsmf> bs_tsmfs;
    std::vector<FoundTsmf> bs4k_tsmfs;
    std::vector<FoundTsmf> cs4k_tsmfs;
    std::vector<FoundTsmf> other_tlv_tsmfs;
    std::vector<FoundTsmf> other_tsmfs;

    for (const auto& t : tsmfs) {
        if (t.ts_type == 0) {
            ++result.tsmf_tlv_count;
        } else {
            ++result.tsmf_ts_count;
        }
        switch (ClassifyTsmfSpace(t.onid, t.ts_type)) {
            case TuningSpaceBucket::Terrestrial: terr_tsmfs.push_back(t); break;
            case TuningSpaceBucket::Bs:          bs_tsmfs.push_back(t); break;
            case TuningSpaceBucket::Bs4k:        bs4k_tsmfs.push_back(t); break;
            case TuningSpaceBucket::Cs4k:        cs4k_tsmfs.push_back(t); break;
            case TuningSpaceBucket::Catv4kTlv:   other_tlv_tsmfs.push_back(t); break;
            case TuningSpaceBucket::CatvTsmf:    other_tsmfs.push_back(t); break;
        }
    }

    int space_idx = 0;
    AppendTsmfSpace(ini, space_idx, "地上D", "TSID", terr_tsmfs);
    AppendTsmfSpace(ini, space_idx, "BS", "TSID", bs_tsmfs);

    if (!singles.empty()) {
        char hdr_buf[64];
        std::snprintf(hdr_buf, sizeof(hdr_buf), "[TuningSpace%02d]\r\n", space_idx++);
        ini += hdr_buf;
        ini += "Name = CATV\r\n";
        ini += "TSMFMode = OFF\r\n";
        for (size_t i = 0; i < singles.size(); ++i) {
            const auto& s = singles[i];
            char line[160];
            std::snprintf(line, sizeof(line), "CH%03zu = %s, %u\r\n",
                          i, s.label.c_str(), s.freq_khz);
            ini += line;
        }
        ini += "\r\n";
    }

    AppendTsmfSpace(ini, space_idx, "BS4K", "TLV", bs4k_tsmfs);
    AppendTsmfSpace(ini, space_idx, "CS4K", "TLV", cs4k_tsmfs);
    AppendTsmfSpace(ini, space_idx, "CATV 4K (TLV)", "TLV", other_tlv_tsmfs);
    AppendTsmfSpace(ini, space_idx, "CATV (TSMF)", "TSID", other_tsmfs);

    return result;
}

bool SaveScanIniAtomic(const std::wstring& out_path,
                       const ScanIniResult& ini_res,
                       std::string* out_error) {
    auto set_err = [&](const std::string& msg) {
        if (out_error) {
            *out_error = msg;
        }
    };

    const size_t total_channels =
        ini_res.single_count + ini_res.tsmf_ts_count + ini_res.tsmf_tlv_count;
    if (out_path.empty() || total_channels == 0 || ini_res.content.empty()) {
        set_err("No channels in scan result; refusing to overwrite existing INI.");
        return false;
    }

    const std::wstring tmp_path =
        out_path + L".tmp." +
        std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64());

    HANDLE h = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "CreateFileW failed (err=%lu)", GetLastError());
        set_err(buf);
        return false;
    }

    size_t offset = 0;
    const size_t total = ini_res.content.size();
    bool write_ok = true;
    DWORD last_err = ERROR_SUCCESS;

    while (offset < total) {
        const size_t rem = total - offset;
        const DWORD chunk = static_cast<DWORD>(rem > 0x100000U ? 0x100000U : rem);
        DWORD written = 0;
        if (!WriteFile(h, ini_res.content.data() + offset, chunk, &written, nullptr) || written == 0) {
            last_err = GetLastError();
            write_ok = false;
            break;
        }
        offset += written;
    }

    if (write_ok && !FlushFileBuffers(h)) {
        last_err = GetLastError();
        write_ok = false;
    }
    CloseHandle(h);

    if (!write_ok) {
        DeleteFileW(tmp_path.c_str());
        char buf[128];
        std::snprintf(buf, sizeof(buf), "WriteFile/FlushFileBuffers failed (err=%lu)", last_err);
        set_err(buf);
        return false;
    }

    if (!MoveFileExW(tmp_path.c_str(), out_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        last_err = GetLastError();
        DeleteFileW(tmp_path.c_str());
        char buf[128];
        std::snprintf(buf, sizeof(buf), "MoveFileExW failed (err=%lu)", last_err);
        set_err(buf);
        return false;
    }

    return true;
}

} // namespace xbox_isdbc
