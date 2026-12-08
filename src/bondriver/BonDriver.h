#pragma once

#include "bondriver/IBonDriver3.h"
#include "core/config_ini.h"
#include "core/tsmf_parser.h"
#include "core/xbox_tuner.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class BonDriverXboxIsdbC : public IBonDriver3 {
public:
    BonDriverXboxIsdbC();
    ~BonDriverXboxIsdbC();

    // IBonDriver
    const BOOL OpenTuner(void) override;
    void CloseTuner(void) override;
    const BOOL SetChannel(const BYTE bCh) override;
    const float GetSignalLevel(void) override;
    const DWORD WaitTsStream(const DWORD dwTimeOut = 0) override;
    const DWORD GetReadyCount(void) override;
    const BOOL GetTsStream(BYTE *pDst, DWORD *pdwSize, DWORD *pdwRemain) override;
    const BOOL GetTsStream(BYTE **ppDst, DWORD *pdwSize, DWORD *pdwRemain) override;
    void PurgeTsStream(void) override;
    void Release(void) override;

    // IBonDriver2
    LPCTSTR GetTunerName(void) override;
    const BOOL IsTunerOpening(void) override;
    LPCTSTR EnumTuningSpace(const DWORD dwSpace) override;
    LPCTSTR EnumChannelName(const DWORD dwSpace, const DWORD dwChannel) override;
    const BOOL SetChannel(const DWORD dwSpace, const DWORD dwChannel) override;
    const DWORD GetCurSpace(void) override;
    const DWORD GetCurChannel(void) override;

    // IBonDriver3
    const DWORD GetTotalDeviceNum(void) override;
    const DWORD GetActiveDeviceNum(void) override;
    const BOOL SetLnbPower(const BOOL bEnable) override;

private:
    void LoadConfiguration();
    std::vector<std::wstring> GetFirmwareSearchDirs() const;
    void OnUsbTsData(const uint8_t* data, size_t size);
    void OnUsbStreamError(uint32_t error_code);
    void SignalPollLoop();

    std::wstring dll_dir_;
    std::wstring ini_path_;
    xbox_isdbc::DriverConfig config_;

    std::unique_ptr<xbox_isdbc::XboxTuner> tuner_;
    xbox_isdbc::ChannelStreamPipeline pipeline_;

    std::mutex api_mutex_;
    std::atomic<bool> tuner_open_{false};

    mutable std::mutex state_mutex_;
    DWORD cur_space_ = 0;
    DWORD cur_channel_ = 0;
    uint32_t cur_freq_khz_ = 0;
    bool cur_locked_ = false;
    bool has_tuned_ = false;
    uint64_t tune_gen_ = 0;

    std::atomic<float> signal_level_db_{0.0f};
    std::atomic<bool> poll_stop_{false};
    HANDLE poll_stop_event_ = nullptr;
    std::thread poll_thread_;

    std::mutex out_buf_mutex_;
    std::vector<uint8_t> last_out_buf_;
};