#pragma once

#include "core/tsmf_parser.h"

#include <cstdint>
#include <string>
#include <vector>

namespace xbox_isdbc {

/// RF channel label and center frequency in kHz for ISDB-C scanning.
struct ScanFreq {
    std::string label;
    uint32_t freq_khz = 0;
};

std::vector<ScanFreq> BuildVhfFreqs();
std::vector<ScanFreq> BuildCatvFreqs();
std::vector<ScanFreq> BuildUhfFreqs();
bool TryBuildScanBandFreqs(const std::wstring& band, std::vector<ScanFreq>& out_freqs);
std::vector<ScanFreq> BuildScanBandFreqs(const std::wstring& band);

/// Compares TSMF multiplex identity and active stream definitions (ignoring continuity_counter/frame_sync).
bool TsmfHeaderConfigEquals(const TsmfHeader& a, const TsmfHeader& b);

/// Tracks consecutive identical TSMF headers during scanning to determine early-completion readiness.
class TsmfScanTracker {
public:
    static constexpr uint64_t kDefaultStableThreshold = 5;

    explicit TsmfScanTracker(uint64_t stable_threshold = kDefaultStableThreshold);

    void Reset();

    /// Feeds one CRC-validated TSMF header; returns true once consecutive identical headers reach threshold.
    bool OnHeader(const TsmfHeader& hdr);

    bool IsStableReady() const { return stable_count_ >= stable_threshold_; }
    bool ConfigChanged() const { return config_changed_; }
    uint64_t TotalHeaders() const { return total_headers_; }
    uint64_t StableCount() const { return stable_count_; }
    bool HasHeader() const { return has_last_; }
    const TsmfHeader& LastHeader() const { return last_header_; }
    bool HasConfirmedHeader() const { return has_confirmed_; }
    const TsmfHeader& ConfirmedHeader() const { return confirmed_header_; }

private:
    uint64_t stable_threshold_;
    uint64_t total_headers_ = 0;
    uint64_t stable_count_ = 0;
    bool has_last_ = false;
    bool config_changed_ = false;
    TsmfHeader last_header_{};
    bool has_confirmed_ = false;
    TsmfHeader confirmed_header_{};
};

enum class ScanOutcome {
    TuneError,
    NoLock,
    StreamFailed,
    NoData,
    TsmfUnconfirmed,
    SingleTs,
    Tsmf,
};

struct ScanObservation {
    bool tune_success = false;
    bool locked = false;
    bool stream_started = false;
    bool stream_aborted = false;
    uint64_t total_packets = 0;
    bool has_pat = false;
    uint16_t pat_tsid = 0xFFFF;
    bool has_tsmf_header = false;
    uint64_t valid_tsmf_headers = 0;
    bool has_confirmed_tsmf = false;
    bool tsmf_unconfirmed = false;
    TsmfHeader last_tsmf_header{};
};

/// Classifies per-frequency scan observation cleanly without confusing failures with single-TS carriers.
ScanOutcome ClassifyScanObservation(const ScanObservation& obs, uint64_t min_tsmf_headers = 5);

/// Computes scanner CLI exit code: 0 = all verified, 1 = no channels saved, 2 = partial scan with unverified freqs.
int DetermineScanExitCode(size_t total_channels, size_t unverified_count);

struct FoundSingle {
    std::string label;
    uint32_t freq_khz = 0;
    float cnr_db = 0.0f;
    uint16_t tsid = 0xFFFF;
    bool has_pat = false;
};

struct FoundTsmf {
    std::string label;
    uint32_t freq_khz = 0;
    float cnr_db = 0.0f;
    uint8_t rel_ts = 0;
    uint16_t tsid = 0xFFFF;
    uint16_t onid = 0xFFFF;
    uint8_t ts_type = 1;
};

enum class TuningSpaceBucket {
    Terrestrial,
    Bs,
    Bs4k,
    Cs4k,
    Catv4kTlv,
    CatvTsmf,
};

TuningSpaceBucket ClassifyTsmfSpace(uint16_t onid, uint8_t ts_type);

struct ScanIniResult {
    std::string content;
    size_t single_count = 0;
    size_t tsmf_ts_count = 0;
    size_t tsmf_tlv_count = 0;
};

/// Generates BonDriver_XboxOne_ISDBC.ini with fixed Japanese tuning space order:
/// 地上D -> BS -> CATV -> BS4K -> CS4K -> CATV 4K (TLV) -> CATV (TSMF).
ScanIniResult GenerateScanIni(const std::vector<FoundSingle>& singles,
                              const std::vector<FoundTsmf>& tsmfs);

/// Atomically writes a non-empty scan INI via a temporary file + FlushFileBuffers + MoveFileExW.
/// Refuses to overwrite existing files when ini_res contains zero channels.
bool SaveScanIniAtomic(const std::wstring& out_path,
                       const ScanIniResult& ini_res,
                       std::string* out_error = nullptr);

} // namespace xbox_isdbc
