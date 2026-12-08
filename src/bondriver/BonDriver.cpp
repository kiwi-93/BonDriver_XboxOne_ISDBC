#include "bondriver/BonDriver.h"
#include "core/logger.h"
#include "core/usb_device.h"

#include <cstring>

namespace {

constexpr const char* kTag = "bondriver";

std::wstring GetThisModulePath() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetThisModulePath),
            &mod)) {
        return {};
    }
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(mod, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return {};
    }
    return std::wstring(path, len);
}

bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
    return false;
}

} // namespace

extern "C" IBonDriver* CreateBonDriver() {
    return new BonDriverXboxIsdbC();
}

BonDriverXboxIsdbC::BonDriverXboxIsdbC() {
    LoadConfiguration();
}

BonDriverXboxIsdbC::~BonDriverXboxIsdbC() {
    CloseTuner();
}

void BonDriverXboxIsdbC::LoadConfiguration() {
    std::wstring mod_path = GetThisModulePath();
    if (!mod_path.empty()) {
        size_t slash = mod_path.find_last_of(L"\\/");
        dll_dir_ = (slash == std::wstring::npos) ? L"." : mod_path.substr(0, slash);

        size_t dot = mod_path.find_last_of(L'.');
        std::wstring base = (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
            ? mod_path
            : mod_path.substr(0, dot);
        ini_path_ = base + L".ini";
    } else {
        dll_dir_ = L".";
        ini_path_ = L"BonDriver_XboxOne_ISDBC.ini";
    }

    if (!config_.LoadFromFile(ini_path_)) {
        config_ = xbox_isdbc::DriverConfig::DefaultWithStandardCatv();
    }

    size_t max_queue_bytes = static_cast<size_t>(config_.buffer_size_kb) * 1024U;
    pipeline_.SetMaxQueueBytes(max_queue_bytes);

    auto& logger = xbox_isdbc::Logger::Instance();
    int lvl = config_.log_level;
    if (lvl < 0) lvl = 0;
    if (lvl > 3) lvl = 3;
    logger.SetLevel(static_cast<xbox_isdbc::LogLevel>(lvl));
    if (!config_.log_file.empty()) {
        std::wstring lp = config_.log_file;
        if (!IsAbsolutePath(lp)) {
            lp = dll_dir_ + L"\\" + lp;
        }
        logger.SetLogFile(lp);
    }
}

std::vector<std::wstring> BonDriverXboxIsdbC::GetFirmwareSearchDirs() const {
    std::vector<std::wstring> dirs;
    if (!config_.firmware_dir.empty()) {
        if (IsAbsolutePath(config_.firmware_dir)) {
            dirs.push_back(config_.firmware_dir);
        } else {
            dirs.push_back(dll_dir_ + L"\\" + config_.firmware_dir);
        }
    }
    dirs.push_back(dll_dir_);
    dirs.push_back(dll_dir_ + L"\\firmware");
    return dirs;
}

const BOOL BonDriverXboxIsdbC::OpenTuner(void) {
    std::lock_guard<std::mutex> lock(api_mutex_);
    if (tuner_open_.load()) {
        return TRUE;
    }

    // Reload configuration on open in case user edited INI
    LoadConfiguration();

    tuner_ = std::make_unique<xbox_isdbc::XboxTuner>();
    if (!tuner_->Open(
            GetFirmwareSearchDirs(),
            config_.dib0700_fw_name,
            config_.mn88472_fw_name,
            config_.device_index,
            config_.device_path)) {
        tuner_.reset();
        return FALSE;
    }

    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        cur_space_ = 0;
        cur_channel_ = 0;
        cur_freq_khz_ = 0;
        cur_locked_ = false;
        has_tuned_ = false;
        ++tune_gen_;
    }
    signal_level_db_.store(0.0f);
    pipeline_.SetActive(true);
    pipeline_.Purge();

    poll_stop_.store(false);
    poll_stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    tuner_open_.store(true);
    poll_thread_ = std::thread(&BonDriverXboxIsdbC::SignalPollLoop, this);

    XBOX_LOG_INFO(kTag, "OpenTuner succeeded");
    return TRUE;
}

void BonDriverXboxIsdbC::CloseTuner(void) {
    {
        std::lock_guard<std::mutex> lock(api_mutex_);
        if (!tuner_open_.load() && !tuner_) {
            return;
        }
        tuner_open_.store(false);
        poll_stop_.store(true);
        pipeline_.SetActive(false);
        if (poll_stop_event_) {
            SetEvent(poll_stop_event_);
        }
    }

    if (poll_thread_.joinable()) {
        poll_thread_.join();
    }
    if (poll_stop_event_) {
        CloseHandle(poll_stop_event_);
        poll_stop_event_ = nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(api_mutex_);
        if (tuner_) {
            tuner_->Close();
            tuner_.reset();
        }
        {
            std::lock_guard<std::mutex> slock(state_mutex_);
            has_tuned_ = false;
            cur_freq_khz_ = 0;
            cur_locked_ = false;
            ++tune_gen_;
        }
        signal_level_db_.store(0.0f);
        pipeline_.Purge();
        {
            std::lock_guard<std::mutex> olock(out_buf_mutex_);
            last_out_buf_.clear();
        }
    }
    XBOX_LOG_INFO(kTag, "CloseTuner completed");
}

const BOOL BonDriverXboxIsdbC::SetChannel(const BYTE bCh) {
    return SetChannel(0, static_cast<DWORD>(bCh));
}

const BOOL BonDriverXboxIsdbC::SetChannel(const DWORD dwSpace, const DWORD dwChannel) {
    std::lock_guard<std::mutex> lock(api_mutex_);
    if (!tuner_open_.load() || !tuner_) {
        return FALSE;
    }
    if (dwSpace >= config_.spaces.size()) {
        return FALSE;
    }
    const auto& space = config_.spaces[dwSpace];
    if (dwChannel >= space.channels.size()) {
        return FALSE;
    }

    const auto& ch = space.channels[dwChannel];

    bool can_fast_switch = false;
    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        can_fast_switch = has_tuned_ && cur_locked_ &&
                          cur_freq_khz_ == ch.freq_khz &&
                          !pipeline_.HasStreamError() &&
                          !tuner_->HasStreamError();
    }

    // Fast TSMF switch when already locked on the exact same RF frequency
    if (can_fast_switch && tuner_->IsStreaming()) {
        pipeline_.SwitchAndPurge(ch.tsmf_mode, ch.tsid, ch.onid, ch.rel_ts, config_.delete_null_packets);
        {
            std::lock_guard<std::mutex> slock(state_mutex_);
            ++tune_gen_;
            cur_space_ = dwSpace;
            cur_channel_ = dwChannel;
        }
        XBOX_LOG_INFO(kTag, "Fast TSMF switch to space=%lu ch=%lu (%u kHz, mode=%d, tsid=0x%04X, rel=%u)",
                      dwSpace, dwChannel, ch.freq_khz, static_cast<int>(ch.tsmf_mode), ch.tsid, ch.rel_ts);
        return TRUE;
    }

    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        ++tune_gen_;
        cur_locked_ = false;
        has_tuned_ = false;
    }

    tuner_->StopStream();
    pipeline_.SwitchAndPurge(ch.tsmf_mode, ch.tsid, ch.onid, ch.rel_ts, config_.delete_null_packets);

    auto res = tuner_->TuneIsdbC(ch.freq_khz * 1000U, config_.lock_timeout_ms);
    if (!res.success) {
        signal_level_db_.store(0.0f);
        return FALSE;
    }

    if (!tuner_->StartStream(
            [this](const uint8_t* data, size_t size) {
                OnUsbTsData(data, size);
            },
            32768,
            16,
            [this](uint32_t err) {
                OnUsbStreamError(err);
            })) {
        std::lock_guard<std::mutex> slock(state_mutex_);
        cur_locked_ = false;
        signal_level_db_.store(0.0f);
        return FALSE;
    }

    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        cur_space_ = dwSpace;
        cur_channel_ = dwChannel;
        cur_freq_khz_ = ch.freq_khz;
        cur_locked_ = res.locked;
        has_tuned_ = true;
        ++tune_gen_;
    }
    signal_level_db_.store(res.locked ? res.status.cnr_db : 0.0f);

    return TRUE;
}

const float BonDriverXboxIsdbC::GetSignalLevel(void) {
    if (!tuner_open_.load()) {
        return 0.0f;
    }
    return signal_level_db_.load();
}

const DWORD BonDriverXboxIsdbC::WaitTsStream(const DWORD dwTimeOut) {
    if (!tuner_open_.load()) {
        return WAIT_FAILED;
    }

    switch (pipeline_.Wait(static_cast<uint32_t>(dwTimeOut))) {
        case xbox_isdbc::StreamWaitResult::Ready:
            return WAIT_OBJECT_0;
        case xbox_isdbc::StreamWaitResult::Timeout:
            return WAIT_TIMEOUT;
        case xbox_isdbc::StreamWaitResult::Error:
        default:
            return WAIT_FAILED;
    }
}

const DWORD BonDriverXboxIsdbC::GetReadyCount(void) {
    return static_cast<DWORD>(pipeline_.ReadyCount());
}

const BOOL BonDriverXboxIsdbC::GetTsStream(BYTE *pDst, DWORD *pdwSize, DWORD *pdwRemain) {
    if (!pdwSize || !pdwRemain) {
        return FALSE;
    }
    std::lock_guard<std::mutex> olock(out_buf_mutex_);
    size_t rem = 0;
    if (!pipeline_.PopChunk(last_out_buf_, rem)) {
        *pdwSize = 0;
        *pdwRemain = 0;
        return FALSE;
    }
    if (pDst && !last_out_buf_.empty()) {
        std::memcpy(pDst, last_out_buf_.data(), last_out_buf_.size());
    }
    *pdwSize = static_cast<DWORD>(last_out_buf_.size());
    *pdwRemain = static_cast<DWORD>(rem);
    return TRUE;
}

const BOOL BonDriverXboxIsdbC::GetTsStream(BYTE **ppDst, DWORD *pdwSize, DWORD *pdwRemain) {
    if (!ppDst || !pdwSize || !pdwRemain) {
        return FALSE;
    }

    std::lock_guard<std::mutex> olock(out_buf_mutex_);
    size_t rem = 0;
    if (!pipeline_.PopChunk(last_out_buf_, rem)) {
        *ppDst = nullptr;
        *pdwSize = 0;
        *pdwRemain = 0;
        return FALSE;
    }

    *ppDst = last_out_buf_.data();
    *pdwSize = static_cast<DWORD>(last_out_buf_.size());
    *pdwRemain = static_cast<DWORD>(rem);
    return TRUE;
}

void BonDriverXboxIsdbC::PurgeTsStream(void) {
    pipeline_.Purge();
}

void BonDriverXboxIsdbC::Release(void) {
    delete this;
}

LPCTSTR BonDriverXboxIsdbC::GetTunerName(void) {
    return config_.tuner_name.c_str();
}

const BOOL BonDriverXboxIsdbC::IsTunerOpening(void) {
    return tuner_open_.load() ? TRUE : FALSE;
}

LPCTSTR BonDriverXboxIsdbC::EnumTuningSpace(const DWORD dwSpace) {
    if (dwSpace >= config_.spaces.size()) {
        return nullptr;
    }
    return config_.spaces[dwSpace].name.c_str();
}

LPCTSTR BonDriverXboxIsdbC::EnumChannelName(const DWORD dwSpace, const DWORD dwChannel) {
    if (dwSpace >= config_.spaces.size()) {
        return nullptr;
    }
    const auto& space = config_.spaces[dwSpace];
    if (dwChannel >= space.channels.size()) {
        return nullptr;
    }
    return space.channels[dwChannel].name.c_str();
}

const DWORD BonDriverXboxIsdbC::GetCurSpace(void) {
    std::lock_guard<std::mutex> slock(state_mutex_);
    return cur_space_;
}

const DWORD BonDriverXboxIsdbC::GetCurChannel(void) {
    std::lock_guard<std::mutex> slock(state_mutex_);
    return cur_channel_;
}

const DWORD BonDriverXboxIsdbC::GetTotalDeviceNum(void) {
    return static_cast<DWORD>(xbox_isdbc::EnumerateXboxTunerDevices(false).size());
}

const DWORD BonDriverXboxIsdbC::GetActiveDeviceNum(void) {
    return static_cast<DWORD>(xbox_isdbc::CountActiveTuners());
}

const BOOL BonDriverXboxIsdbC::SetLnbPower(const BOOL /*bEnable*/) {
    return TRUE;
}

void BonDriverXboxIsdbC::OnUsbTsData(const uint8_t* data, size_t size) {
    if (!tuner_open_.load() || !data || size == 0) {
        return;
    }
    pipeline_.ProcessAndEnqueue(data, size);
}

void BonDriverXboxIsdbC::OnUsbStreamError(uint32_t error_code) {
    XBOX_LOG_ERR(kTag, "USB stream error (%u), notifying waiters", error_code);
    pipeline_.NotifyStreamError();
    {
        std::lock_guard<std::mutex> slock(state_mutex_);
        cur_locked_ = false;
    }
    signal_level_db_.store(0.0f);
}

void BonDriverXboxIsdbC::SignalPollLoop() {
    while (!poll_stop_.load()) {
        DWORD w = WaitForSingleObject(poll_stop_event_, 400);
        if (w == WAIT_OBJECT_0 || poll_stop_.load()) {
            break;
        }

        bool should_poll = false;
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> slock(state_mutex_);
            should_poll = tuner_open_.load() && has_tuned_ &&
                          !pipeline_.HasStreamError() &&
                          !(tuner_ && tuner_->HasStreamError());
            gen = tune_gen_;
        }

        if (should_poll && tuner_) {
            xbox_isdbc::DemodStatus st{};
            if (tuner_->ReadStatus(st)) {
                std::lock_guard<std::mutex> slock(state_mutex_);
                if (tuner_open_.load() && has_tuned_ && tune_gen_ == gen &&
                    !pipeline_.HasStreamError() &&
                    !(tuner_ && tuner_->HasStreamError())) {
                    cur_locked_ = st.has_lock;
                    signal_level_db_.store(st.has_lock ? st.cnr_db : 0.0f);
                }
            }
        }
    }
}