# Third-Party & Licensing Notices (BonDriver_XboxOne_ISDBC)

## 1. Core Hardware Driver, BonDriver, and CLI Scanner (`src/core/`, `src/bondriver/`, `src/scanner/`)
These components incorporate register sequences, protocol logic, and fixes derived from:
- Linux kernel media drivers (`dib0700`, `mn88472`, `tda18250`) — **GPL-2.0-or-later**
- `kiwi-93/xbox-one-isdbc-dkms` (ISDB-C 6 MHz TDA18250 IF filter / MN88472 `SYS_DVBC_ANNEX_C` fixes) — **GPL-2.0**

Accordingly, `xbox_isdbc_core`, `BonDriver_XboxOne_ISDBC.dll`, and `xbox-isdbc-scan.exe` are distributed under **GPL-2.0** (see `LICENSE`).

## 2. Standalone WinUSB CLI Driver Helper (`src/driver_installer/`)
`xbox-isdbc-driver.exe` is an independent executable that does **not** link `xbox_isdbc_core` or any GPL-2.0 kernel-derived code.
It statically links **libwdi** (`v1.5.1`, Copyright (c) 2010-2023 Pete Batard), which is licensed under **LGPL-3.0-or-later** (see `COPYING.LGPL-3.0` and `COPYING.GPL-3.0`).
The standalone `src/driver_installer/` source code is licensed under **LGPL-3.0-or-later**.

### Modifications Made to `libwdi` v1.5.1
In `src/driver_installer/CMakeLists.txt` and `src/driver_installer/libwdi_override/`, the following changes are applied when building `xbox-isdbc-driver.exe`:
- Configure-time patch to `libwdi/libwdi.c` (`INBOX_WINUSB_ONLY` support) so Windows 10/11 inbox `winusb.sys` can be installed without requiring WDK redistributable binaries.
- Custom inbox WinUSB templates and embedded helper headers in `src/driver_installer/libwdi_override/` (`winusb.inf.in`, `winusb.cat.in`, `embedder.h`, `embedder_files.h`).

## 3. Source Code, Rebuilding, and Relinking (GPL-2.0 / LGPL-3.0)
Complete corresponding source code (including build scripts, `CMakeLists.txt`, `src/`, `driver/`, `config/`, and `tests/`) for binary releases is provided at:
- Repository: https://github.com/kiwi-93/BonDriver_XboxOne_ISDBC
- Releases: https://github.com/kiwi-93/BonDriver_XboxOne_ISDBC/releases

Everything required to rebuild all components and relink `xbox-isdbc-driver.exe` against customized `libwdi` sources or `src/driver_installer/libwdi_override/` is included.

To rebuild and relink all binaries (including `xbox-isdbc-driver.exe` against a modified version of `libwdi`):
1. Install Visual Studio 2022 (or Build Tools 2022) with C++ x86/x64 build tools and CMake 3.24+.
2. Replace or customize the `libwdi` FetchContent source or `src/driver_installer/libwdi_override/` if desired.
3. Run:
   ```powershell
   .\scripts\build.ps1 -Configuration Release
   ```
4. Built architecture binaries (`x64\`, `x86\`) and shared helper/license files (`out\`) are staged under `out\`.

## 4. Firmware Files
`dvb-usb-dib0700-1.20.fw` (33,768 bytes, SHA-256 `74F5FFEB43767E1AF6D379D6CC2E0EFEAA54455D030BCD71D95F0F2A908C672A`) and `dvb-demod-mn88472-02.fw` (2,012 bytes, SHA-256 `7BE4B8304B5FBF5330B7565B82A7BBC16C46850278782C639643056C2E9C6196`) are third-party firmware binaries obtained separately by the user (for example, from `LibreELEC/dvb-firmware`) and are **not** redistributed inside binary release archives.
