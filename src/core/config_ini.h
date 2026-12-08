#pragma once

#include "core/tsmf_parser.h"
#include <cstdint>
#include <string>
#include <vector>

namespace xbox_isdbc {

struct ChannelEntry {
    std::wstring name;
    uint32_t freq_khz = 0;
    uint16_t tsid = 0xFFFF;
    uint16_t onid = 0xFFFF;
    uint8_t rel_ts = 0; // 1..15 (0 = unset)
    TsmfMode tsmf_mode = TsmfMode::Off;
};

struct TuningSpace {
    std::wstring name;
    TsmfMode default_tsmf_mode = TsmfMode::Off;
    std::vector<ChannelEntry> channels;
};

struct DriverConfig {
    std::wstring tuner_name = L"Xbox One Digital TV Tuner (ISDB-C)";
    int device_index = -1; // -1 = auto first free via mutex
    std::wstring device_path;

    std::wstring firmware_dir;
    std::wstring dib0700_fw_name = L"dvb-usb-dib0700-1.20.fw";
    std::wstring mn88472_fw_name = L"dvb-demod-mn88472-02.fw";

    uint32_t lock_timeout_ms = 1500;
    bool delete_null_packets = false;
    uint32_t buffer_size_kb = 4096;
    std::wstring log_file;
    int log_level = 1;

    std::vector<TuningSpace> spaces;

    static DriverConfig DefaultWithStandardCatv();
    bool LoadFromFile(const std::wstring& ini_path);
    bool LoadFromString(const std::wstring& content);
};

} // namespace xbox_isdbc
