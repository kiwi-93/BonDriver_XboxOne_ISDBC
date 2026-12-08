#include "core/config_ini.h"
#include "core/scan_logic.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <vector>

namespace xbox_isdbc {

namespace {

std::wstring Trim(std::wstring s) {
    while (!s.empty() && std::iswspace(s.front())) s.erase(s.begin());
    while (!s.empty() && std::iswspace(s.back())) s.pop_back();
    return s;
}

std::wstring ToLower(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool StartsWithInsensitive(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    return _wcsnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
}

std::wstring Utf8ToWide(const char* data, size_t bytes) {
    if (!data || bytes == 0) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(bytes), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(bytes), out.data(), needed);
    return out;
}

std::vector<std::wstring> SplitComma(const std::wstring& s) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= s.size()) {
        size_t comma = s.find(L',', start);
        if (comma == std::wstring::npos) {
            parts.push_back(Trim(s.substr(start)));
            break;
        }
        parts.push_back(Trim(s.substr(start, comma - start)));
        start = comma + 1;
    }
    return parts;
}

bool ParseUInt32(const std::wstring& s, uint32_t& out) {
    std::wstring t = Trim(s);
    if (t.empty()) return false;
    wchar_t* end = nullptr;
    unsigned long v = std::wcstoul(t.c_str(), &end, 0);
    if (end == t.c_str() || *end != L'\0') return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool ParseInt32(const std::wstring& s, int32_t& out) {
    std::wstring t = Trim(s);
    if (t.empty()) return false;
    wchar_t* end = nullptr;
    long v = std::wcstol(t.c_str(), &end, 0);
    if (end == t.c_str() || *end != L'\0') return false;
    out = static_cast<int32_t>(v);
    return true;
}

TsmfMode ParseTsmfMode(const std::wstring& s, TsmfMode fallback) {
    std::wstring t = ToLower(Trim(s));
    if (t == L"off" || t == L"0" || t == L"none") return TsmfMode::Off;
    if (t == L"tsid" || t == L"1") return TsmfMode::Tsid;
    if (t == L"relative" || t == L"rel" || t == L"2") return TsmfMode::Relative;
    if (t == L"tlv" || t == L"3") return TsmfMode::Tlv;
    return fallback;
}

void AppendStandardCatvChannels(TuningSpace& space) {
    for (const auto& f : BuildCatvFreqs()) {
        ChannelEntry e;
        e.name.assign(f.label.begin(), f.label.end());
        e.freq_khz = f.freq_khz;
        e.tsmf_mode = TsmfMode::Off;
        space.channels.push_back(std::move(e));
    }
}

} // namespace

DriverConfig DriverConfig::DefaultWithStandardCatv() {
    DriverConfig cfg;
    TuningSpace catv;
    catv.name = L"CATV (C13-C63)";
    catv.default_tsmf_mode = TsmfMode::Off;
    AppendStandardCatvChannels(catv);
    cfg.spaces.push_back(std::move(catv));
    return cfg;
}

bool DriverConfig::LoadFromFile(const std::wstring& ini_path) {
    HANDLE h = CreateFileW(ini_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }

    std::vector<uint8_t> raw(static_cast<size_t>(sz.QuadPart));
    DWORD read_bytes = 0;
    BOOL ok = ReadFile(h, raw.data(), static_cast<DWORD>(raw.size()), &read_bytes, nullptr);
    CloseHandle(h);
    if (!ok || read_bytes != raw.size()) {
        return false;
    }

    std::wstring content;
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        // UTF-16 LE BOM
        size_t wchar_count = (raw.size() - 2) / 2;
        content.resize(wchar_count);
        std::memcpy(content.data(), raw.data() + 2, wchar_count * 2);
    } else if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        // UTF-8 BOM
        content = Utf8ToWide(reinterpret_cast<const char*>(raw.data() + 3), raw.size() - 3);
    } else {
        content = Utf8ToWide(reinterpret_cast<const char*>(raw.data()), raw.size());
    }

    return LoadFromString(content);
}

bool DriverConfig::LoadFromString(const std::wstring& content) {
    *this = DriverConfig{};

    std::wstring current_section;
    TuningSpace* current_space = nullptr;

    size_t pos = 0;
    while (pos <= content.size()) {
        size_t eol = content.find(L'\n', pos);
        std::wstring line = (eol == std::wstring::npos)
            ? content.substr(pos)
            : content.substr(pos, eol - pos);
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }
        line = Trim(line);

        if (eol == std::wstring::npos) {
            pos = content.size() + 1;
        } else {
            pos = eol + 1;
        }

        if (line.empty() || line.front() == L';' || line.front() == L'#') {
            continue;
        }

        if (line.front() == L'[' && line.back() == L']') {
            current_section = Trim(line.substr(1, line.size() - 2));
            current_space = nullptr;
            if (StartsWithInsensitive(current_section, L"TuningSpace")) {
                spaces.emplace_back();
                current_space = &spaces.back();
                current_space->name = current_section;
            }
            continue;
        }

        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) {
            continue;
        }

        std::wstring key = Trim(line.substr(0, eq));
        std::wstring val = Trim(line.substr(eq + 1));
        std::wstring key_lower = ToLower(key);

        if (_wcsicmp(current_section.c_str(), L"General") == 0) {
            if (key_lower == L"tunername") {
                if (!val.empty()) tuner_name = val;
            } else if (key_lower == L"deviceindex") {
                int32_t v = -1;
                if (ParseInt32(val, v)) device_index = v;
            } else if (key_lower == L"devicepath") {
                device_path = val;
            } else if (key_lower == L"firmwaredir") {
                firmware_dir = val;
            } else if (key_lower == L"dib0700firmware") {
                if (!val.empty()) dib0700_fw_name = val;
            } else if (key_lower == L"mn88472firmware") {
                if (!val.empty()) mn88472_fw_name = val;
            } else if (key_lower == L"locktimeoutms") {
                uint32_t v = 1500;
                if (ParseUInt32(val, v) && v > 0) lock_timeout_ms = v;
            } else if (key_lower == L"deletenullpackets") {
                uint32_t v = 0;
                if (ParseUInt32(val, v)) delete_null_packets = (v != 0);
            } else if (key_lower == L"buffersizekb") {
                uint32_t v = 4096;
                if (ParseUInt32(val, v) && v >= 64) buffer_size_kb = v;
            } else if (key_lower == L"logfile") {
                log_file = val;
            } else if (key_lower == L"loglevel") {
                int32_t v = 1;
                if (ParseInt32(val, v)) log_level = v;
            }
        } else if (current_space != nullptr) {
            if (key_lower == L"name") {
                if (!val.empty()) current_space->name = val;
            } else if (key_lower == L"tsmfmode") {
                current_space->default_tsmf_mode = ParseTsmfMode(val, TsmfMode::Off);
            } else if (StartsWithInsensitive(key_lower, L"ch")) {
                auto parts = SplitComma(val);
                if (parts.size() >= 2) {
                    uint32_t freq_khz = 0;
                    if (ParseUInt32(parts[1], freq_khz) && freq_khz > 0) {
                        ChannelEntry ch;
                        ch.name = parts[0];
                        ch.freq_khz = freq_khz;
                        ch.tsmf_mode = current_space->default_tsmf_mode;

                        if (parts.size() >= 3 && !parts[2].empty()) {
                            uint32_t tsid = 0xFFFF;
                            if (ParseUInt32(parts[2], tsid)) {
                                ch.tsid = static_cast<uint16_t>(tsid & 0xFFFF);
                            }
                        }
                        if (parts.size() >= 4 && !parts[3].empty()) {
                            uint32_t onid = 0xFFFF;
                            if (ParseUInt32(parts[3], onid)) {
                                ch.onid = static_cast<uint16_t>(onid & 0xFFFF);
                            }
                        }
                        if (parts.size() >= 5 && !parts[4].empty()) {
                            uint32_t rel = 0;
                            if (ParseUInt32(parts[4], rel) && rel <= 15) {
                                ch.rel_ts = static_cast<uint8_t>(rel);
                            }
                        }
                        if (parts.size() >= 6 && !parts[5].empty()) {
                            ch.tsmf_mode = ParseTsmfMode(parts[5], ch.tsmf_mode);
                        }
                        current_space->channels.push_back(std::move(ch));
                    }
                }
            }
        }
    }

    // Remove any completely empty TuningSpace entries? Keep them only if they have channels
    spaces.erase(
        std::remove_if(spaces.begin(), spaces.end(),
                       [](const TuningSpace& s) { return s.channels.empty(); }),
        spaces.end());

    if (spaces.empty()) {
        TuningSpace catv;
        catv.name = L"CATV (C13-C63)";
        catv.default_tsmf_mode = TsmfMode::Off;
        AppendStandardCatvChannels(catv);
        spaces.push_back(std::move(catv));
    }

    return true;
}

} // namespace xbox_isdbc
