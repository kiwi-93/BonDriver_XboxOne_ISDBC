#include <windows.h>
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <setupapi.h>

#include "libwdi.h"

#include <cstdio>
#include <cwctype>
#include <set>
#include <string>
#include <vector>

namespace {

constexpr unsigned short kXboxVid = 0x045E;
constexpr unsigned short kXboxPid = 0x02D5;
constexpr char kXboxTunerInterfaceGuid[] = "{9A7E4B21-6C3D-4F18-B2A5-8E1D3F6C9042}";
constexpr wchar_t kProjectProvider[] = L"Xbox One ISDB-C Project";

struct DeviceEntry {
    unsigned short vid = 0;
    unsigned short pid = 0;
    bool is_composite = false;
    unsigned char mi = 0;
    std::string desc;
    std::string driver;
    std::string device_id;
    std::string hardware_id;
    std::wstring provider;
    std::wstring inf_path;
    std::wstring service;
};

std::wstring Utf8ToWide(const char* s) {
    if (!s || !*s) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), needed);
    return out;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring ToLower(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool IsOemInfName(const std::wstring& inf_path) {
    std::wstring lower = ToLower(inf_path);
    return lower.size() > 7 &&
           lower.rfind(L"oem", 0) == 0 &&
           lower.compare(lower.size() - 4, 4, L".inf") == 0;
}

std::wstring ReadDevicePropertyString(HDEVINFO dev_set, SP_DEVINFO_DATA& dev_data, const DEVPROPKEY& key) {
    DEVPROPTYPE prop_type = 0;
    DWORD needed = 0;
    SetupDiGetDevicePropertyW(dev_set, &dev_data, &key, &prop_type, nullptr, 0, &needed, 0);
    if (needed == 0) {
        return {};
    }
    std::vector<wchar_t> buf((needed / sizeof(wchar_t)) + 2, L'\0');
    if (!SetupDiGetDevicePropertyW(dev_set, &dev_data, &key, &prop_type,
                                   reinterpret_cast<PBYTE>(buf.data()),
                                   static_cast<DWORD>(buf.size() * sizeof(wchar_t)),
                                   nullptr, 0)) {
        return {};
    }
    if (prop_type != DEVPROP_TYPE_STRING) {
        return {};
    }
    return std::wstring(buf.data());
}

void PopulateSetupApiMetadata(std::vector<DeviceEntry>& entries) {
    if (entries.empty()) return;

    HDEVINFO dev_set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (dev_set == INVALID_HANDLE_VALUE) {
        return;
    }

    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(dev_data);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(dev_set, i, &dev_data); ++i) {
        wchar_t id_buf[512]{};
        if (!SetupDiGetDeviceInstanceIdW(dev_set, &dev_data, id_buf, 512, nullptr)) {
            continue;
        }
        for (auto& e : entries) {
            if (e.device_id.empty()) continue;
            std::wstring w_id = Utf8ToWide(e.device_id.c_str());
            if (_wcsicmp(id_buf, w_id.c_str()) == 0) {
                e.provider = ReadDevicePropertyString(dev_set, dev_data, DEVPKEY_Device_DriverProvider);
                e.inf_path = ReadDevicePropertyString(dev_set, dev_data, DEVPKEY_Device_DriverInfPath);
                e.service  = ReadDevicePropertyString(dev_set, dev_data, DEVPKEY_Device_Service);
            }
        }
    }

    SetupDiDestroyDeviceInfoList(dev_set);
}

std::vector<DeviceEntry> EnumerateXboxDevices() {
    std::vector<DeviceEntry> out;
    struct wdi_options_create_list opts{};
    opts.list_all = TRUE;
    opts.list_hubs = FALSE;
    opts.trim_whitespaces = TRUE;

    struct wdi_device_info* list = nullptr;
    int r = wdi_create_list(&list, &opts);
    if (r != WDI_SUCCESS && r != WDI_ERROR_NO_DEVICE) {
        std::fprintf(stderr, "[ERR] デバイス一覧の取得に失敗: %s\n", wdi_strerror(r));
        return out;
    }

    for (struct wdi_device_info* dev = list; dev != nullptr; dev = dev->next) {
        if (dev->vid != kXboxVid || dev->pid != kXboxPid) {
            continue;
        }
        DeviceEntry e;
        e.vid = dev->vid;
        e.pid = dev->pid;
        e.is_composite = (dev->is_composite != FALSE);
        e.mi = dev->mi;
        e.desc = dev->desc ? dev->desc : "Xbox One Digital TV Tuner";
        e.driver = dev->driver ? dev->driver : "(なし)";
        e.device_id = dev->device_id ? dev->device_id : "";
        e.hardware_id = dev->hardware_id ? dev->hardware_id : "";
        out.push_back(std::move(e));
    }

    if (list) {
        wdi_destroy_list(list);
    }

    PopulateSetupApiMetadata(out);
    return out;
}

int CmdStatus() {
    auto devs = EnumerateXboxDevices();
    std::printf("検出された Xbox One Digital TV Tuner (045E:02D5): %zu 台\n", devs.size());
    for (size_t i = 0; i < devs.size(); ++i) {
        const auto& d = devs[i];
        std::string provider_utf8 = d.provider.empty() ? "(不明)" : WideToUtf8(d.provider);
        std::string inf_utf8 = d.inf_path.empty() ? "(なし)" : WideToUtf8(d.inf_path);
        std::printf("  [%zu] %s\n", i, d.desc.c_str());
        std::printf("      Driver   : %s\n", d.driver.c_str());
        std::printf("      Provider : %s\n", provider_utf8.c_str());
        std::printf("      INF Path : %s\n", inf_utf8.c_str());
        std::printf("      DeviceID : %s\n", d.device_id.c_str());
    }
    return 0;
}

int CmdInstall(const std::wstring& target_device_id) {
    auto devs = EnumerateXboxDevices();
    if (devs.empty()) {
        std::fprintf(stderr, "[ERR] Xbox One Digital TV Tuner (045E:02D5) が見つかりません。\n"
                             "      USB ポートに接続されているか確認してください。\n");
        return 1;
    }

    std::vector<DeviceEntry> targets;
    for (const auto& entry : devs) {
        if (!target_device_id.empty()) {
            std::wstring wid = Utf8ToWide(entry.device_id.c_str());
            if (_wcsicmp(wid.c_str(), target_device_id.c_str()) != 0) {
                continue;
            }
        }
        targets.push_back(entry);
    }

    if (targets.empty()) {
        std::fprintf(stderr, "[ERR] 指定された DeviceID に一致するチューナーが見つかりません: %s\n",
                     WideToUtf8(target_device_id).c_str());
        return 1;
    }

    wchar_t temp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp_dir);
    std::wstring drv_dir = std::wstring(temp_dir) + L"xbox_one_winusb_drv";
    std::string drv_dir_utf8 = WideToUtf8(drv_dir);
    const char* inf_name = "xbox_one_tuner_winusb.inf";

    int failures = 0;
    for (size_t i = 0; i < targets.size(); ++i) {
        auto& entry = targets[i];
        std::printf("[%zu/%zu] %s (現在: %s)\n", i + 1, targets.size(),
                    entry.desc.c_str(), entry.driver.c_str());

        wdi_device_info dev{};
        dev.vid = entry.vid;
        dev.pid = entry.pid;
        dev.is_composite = entry.is_composite ? TRUE : FALSE;
        dev.mi = entry.mi;
        dev.desc = entry.desc.data();
        dev.driver = entry.driver.data();
        dev.device_id = entry.device_id.empty() ? nullptr : entry.device_id.data();
        dev.hardware_id = entry.hardware_id.empty() ? nullptr : entry.hardware_id.data();

        wdi_options_prepare_driver prep{};
        prep.driver_type = WDI_WINUSB;
        prep.vendor_name = const_cast<char*>("Xbox One ISDB-C Project");
        prep.device_guid = const_cast<char*>(kXboxTunerInterfaceGuid);
        prep.disable_cat = FALSE;
        prep.disable_signing = FALSE;

        std::printf("  .inf / .cat を生成・自己署名中...\n");
        int r = wdi_prepare_driver(&dev, drv_dir_utf8.c_str(), inf_name, &prep);
        if (r != WDI_SUCCESS) {
            std::fprintf(stderr, "  [ERR] wdi_prepare_driver 失敗: %s\n", wdi_strerror(r));
            ++failures;
            continue;
        }

        wdi_options_install_driver inst{};
        inst.hWnd = nullptr;
        inst.install_filter_driver = FALSE;
        inst.pending_install_timeout = 60000;

        std::printf("  WinUSB ドライバをインストール中（数十秒かかる場合があります）...\n");
        r = wdi_install_driver(&dev, drv_dir_utf8.c_str(), inf_name, &inst);
        if (r != WDI_SUCCESS) {
            std::fprintf(stderr, "  [ERR] wdi_install_driver 失敗: %s\n", wdi_strerror(r));
            ++failures;
            continue;
        }
        std::printf("  [OK] WinUSB のインストールが完了しました。\n");
    }

    return failures == 0 ? 0 : 1;
}

int CmdUninstall(const std::wstring& target_device_id, bool force_all) {
    auto devs = EnumerateXboxDevices();
    if (devs.empty()) {
        std::fprintf(stderr, "[ERR] Xbox One Digital TV Tuner (045E:02D5) が見つかりません。\n");
        return 1;
    }

    HDEVINFO dev_set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (dev_set == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "[ERR] SetupDiGetClassDevsW に失敗しました。\n");
        return 1;
    }

    int failures = 0;
    int removed = 0;
    std::set<std::wstring> candidate_oem_infs;
    std::set<std::wstring> infs_still_in_use;

    for (const auto& entry : devs) {
        std::wstring target = Utf8ToWide(entry.device_id.c_str());
        if (target.empty()) {
            ++failures;
            continue;
        }

        bool matches_id = target_device_id.empty() ||
                          (_wcsicmp(target.c_str(), target_device_id.c_str()) == 0);
        bool is_project_provider = (_wcsicmp(entry.provider.c_str(), kProjectProvider) == 0);

        if (!matches_id) {
            if (!entry.inf_path.empty()) {
                infs_still_in_use.insert(ToLower(entry.inf_path));
            }
            continue;
        }

        if (!is_project_provider && !force_all) {
            std::printf("[SKIP] %s (%s)\n"
                        "       現在のプロバイダー \"%s\" は本プロジェクト導入のものではありません。\n"
                        "       他プロバイダーのドライバ（VID_045E&PID_02D5 割り当て済み全般）も強制解除するには --force-all を指定してください。\n"
                        "       この 1 台だけに限定して強制解除する場合は --device-id \"%s\" --force-all を併用してください。\n",
                        entry.desc.c_str(), entry.device_id.c_str(),
                        entry.provider.empty() ? "(不明)" : WideToUtf8(entry.provider).c_str(),
                        entry.device_id.c_str());
            if (!entry.inf_path.empty()) {
                infs_still_in_use.insert(ToLower(entry.inf_path));
            }
            continue;
        }

        if (is_project_provider && IsOemInfName(entry.inf_path)) {
            candidate_oem_infs.insert(ToLower(entry.inf_path));
        }

        SP_DEVINFO_DATA dev_data{};
        dev_data.cbSize = sizeof(dev_data);
        bool found = false;
        for (DWORD i = 0; SetupDiEnumDeviceInfo(dev_set, i, &dev_data); ++i) {
            wchar_t id_buf[512]{};
            if (!SetupDiGetDeviceInstanceIdW(dev_set, &dev_data, id_buf, 512, nullptr)) {
                continue;
            }
            if (_wcsicmp(id_buf, target.c_str()) == 0) {
                found = true;
                BOOL reboot = FALSE;
                std::printf("アンインストール中: %s (%s)\n", entry.desc.c_str(), entry.device_id.c_str());
                if (DiUninstallDevice(nullptr, dev_set, &dev_data, 0, &reboot)) {
                    ++removed;
                    std::printf("  [OK] デバイスの削除完了%s\n", reboot ? "（再起動が必要）" : "");
                } else {
                    std::fprintf(stderr, "  [ERR] DiUninstallDevice 失敗 (err=%lu)\n", GetLastError());
                    if (!entry.inf_path.empty()) {
                        infs_still_in_use.insert(ToLower(entry.inf_path));
                    }
                    ++failures;
                }
                break;
            }
        }
        if (!found) {
            std::fprintf(stderr, "[ERR] デバイスが見つかりませんでした: %s\n", entry.device_id.c_str());
            if (!entry.inf_path.empty()) {
                infs_still_in_use.insert(ToLower(entry.inf_path));
            }
            ++failures;
        }
    }
    SetupDiDestroyDeviceInfoList(dev_set);

    for (const auto& oem_inf : candidate_oem_infs) {
        if (infs_still_in_use.find(oem_inf) != infs_still_in_use.end()) {
            std::printf("ドライバパッケージ %s は他のデバイスのため保持しました。\n",
                        WideToUtf8(oem_inf).c_str());
            continue;
        }
        std::printf("ドライバパッケージを削除中: %s\n", WideToUtf8(oem_inf).c_str());
        if (SetupUninstallOEMInfW(oem_inf.c_str(), 0, nullptr)) {
            std::printf("  [OK] OEM INF 削除完了\n");
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND) {
                std::printf("  [INFO] OEM INF はすでに削除されています (%s)\n",
                            WideToUtf8(oem_inf).c_str());
            } else {
                std::fprintf(stderr, "  [ERR] SetupUninstallOEMInfW 失敗 (err=%lu)\n", err);
                ++failures;
            }
        }
    }

    if (removed > 0) {
        std::printf("PnP デバイスを再スキャン中...\n");
        DEVINST root = 0;
        CONFIGRET cr = CM_Locate_DevNodeW(&root, nullptr, CM_LOCATE_DEVNODE_NORMAL);
        if (cr == CR_SUCCESS) {
            cr = CM_Reenumerate_DevNode(root, CM_REENUMERATE_SYNCHRONOUS);
        }
        if (cr != CR_SUCCESS) {
            std::fprintf(stderr, "[ERR] PnP デバイスの再スキャンに失敗 (CONFIGRET=0x%08lX)\n",
                         static_cast<unsigned long>(cr));
            ++failures;
        }
    } else if (failures == 0) {
        std::printf("[INFO] 解除対象の本プロジェクト管理 WinUSB デバイスはありませんでした。\n");
        return 1;
    }

    return failures == 0 ? 0 : 1;
}

void PrintUsage() {
    std::printf(
        "Xbox One Digital TV Tuner (045E:02D5) WinUSB Driver Tool\n\n"
        "Usage:\n"
        "  xbox-isdbc-driver.exe --install   [--device-id <instance_id>] [--pause]\n"
        "  xbox-isdbc-driver.exe --uninstall [--device-id <instance_id>] [--force-all] [--pause]\n"
        "  xbox-isdbc-driver.exe --status    [--pause]\n\n"
        "Options:\n"
        "  --device-id <instance_id>  Target only the matching 045E:02D5 device instance\n"
        "  --force-all                With --uninstall, also remove non-project drivers on 045E:02D5\n"
        "  --pause                    Wait for Enter before exiting\n");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);

    enum class Action { None, Install, Uninstall, Status };
    Action action = Action::None;
    bool pause_exit = false;
    bool force_all = false;
    std::wstring target_device_id;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--install") {
            action = Action::Install;
        } else if (arg == L"--uninstall") {
            action = Action::Uninstall;
        } else if (arg == L"--status") {
            action = Action::Status;
        } else if (arg == L"--device-id") {
            if (i + 1 >= argc) {
                PrintUsage();
                return 1;
            }
            target_device_id = argv[++i];
        } else if (arg == L"--force-all") {
            force_all = true;
        } else if (arg == L"--pause") {
            pause_exit = true;
        } else {
            PrintUsage();
            return 1;
        }
    }

    int rc = 0;
    switch (action) {
        case Action::Install:   rc = CmdInstall(target_device_id); break;
        case Action::Uninstall: rc = CmdUninstall(target_device_id, force_all); break;
        case Action::Status:    rc = CmdStatus(); break;
        case Action::None:      PrintUsage(); rc = 1; break;
    }

    if (pause_exit) {
        std::printf("\nEnter キーを押すと終了します...");
        std::fflush(stdout);
        std::getchar();
    }
    return rc;
}