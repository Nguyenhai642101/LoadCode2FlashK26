# K26 SOM Unified Flasher (QSPI / eMMC Auto-Detect)

Standalone Windows 10/11 (x64) desktop programmer (**C++17 + Qt 6 Widgets**, Qt Designer `.ui` + VS Code Dark+ `theme.qss`) for flashing firmware packages (`.flash`) into **AMD/Xilinx Kria K26 SOM / KV260** — automatically detecting hardware Boot Mode (**512 Mb QSPI NOR Flash** at offset `0x00200000` or **16 GB Onboard eMMC SD0** FAT32 `/BOOT.BIN` at `LBA 3144`) — **with zero Vivado/Vitis installation required** and total size strictly under **100 MB** (`~17 MB` installer / `~40 MB` installed).

> **Security Note:** This repository contains R&D packaging scripts (`scripts/pack_flash.ps1`, `scripts/pack_flash_emmc.bat`, `scripts/unpack_flash.ps1`) and `.flash` format tests. **Keep the GitHub repository Private.** R&D scripts and `plans/` are automatically excluded from the factory installer (`dist/K26Flasher-Setup-1.0.0.exe`).

---

## Key Features

### Unified QSPI + eMMC Flashing Engine & Hardware Reliability
- **Zero Vivado/Vitis Dependency:** Bundles minimal OpenOCD 0.12 + two custom bare-metal AArch64 flashers compiled with `-mstrict-align` (`target_flasher/bin/k26_qspi_flasher.elf` ~10.8 KB and `target_flasher/bin/k26_emmc_flasher.elf` ~11.8 KB) embedded directly inside `K26Flasher.exe`.
- **Auto-Detect Hardware Boot Mode on `Connect`:** Probes real XCK26 silicon (`IDCODE` with Xilinx MID `0x049`, DAP AXI examine, `CSU_IDCODE 0xFFCA0040`, and `CRL_APB.BOOT_MODE_POR 0xFF5E0204`) to detect `QSPI32 (0x2)` / `QSPI24 (0x1)` vs `eMMC (0x6)`. Clicking **Disconnect** or unplugging USB clears cached Boot Mode so reconnecting always re-detects fresh from hardware.
- **Board Power OFF Guard (`K26_BOARD_POWER_OFF`):** Catches USB-bus-powered FT4232H boards when 12V carrier power is OFF — refuses to lock `Connected`, never shows a bogus `0x0` Boot Mode, warns clearly (`USB JTAG OK — Board Power OFF`), and re-verifies silicon power at Step 1 on `Start Flash`.
- **Target Mismatch Blocking on `Start Flash`:** `.flash` packages carry `"target": "qspi"` or `"emmc"` in `manifest.json` (legacy packages default to `qspi`). Selecting a file or connecting never triggers spurious alerts; clicking **Start Flash** (or Verify/Erase) when connected & detected with a mismatched target blocks immediately with a clear error banner and zero flash/eMMC writes.
- **Works on Blank & Production SOMs (No `pmufw.elf`):**
  - **QSPI Path:** Overrides `BOOT_MODE_USER = 0x0100`, runs `fsbl.elf`, unlocks QSPI Block Protection (`RDSR & 0x7C`), flashes at offset **`0x00200000`** (preserving KV260 Image Selector `0x000000..0x1FFFFF`), verifies full CRC32 readback, and restores QSPI32 (`0x2100`).
  - **eMMC Path (Production K26C/K26I SOM):** Runs SD0-enabled `fsbl.elf`, initializes Arasan SDHCI 3.0 (`0xFF160000`, 1.8V 8-bit 25 MHz SDR), auto-clears `EXT_CSD[179]` to `0x00` (User Data Area), builds a deterministic Microsoft/UG1085-compliant **MBR (`LBA 0`) + 260 MB FAT32 Partition 1 (`66,424` clusters, `LBA 2048..3143`) + contiguous `/BOOT.BIN` (`LBA 3144`)** via pure C++17 `Fat32BootImageBuilder`, verifies IEEE CRC32 on MBR + FAT32 + `/BOOT.BIN`, and restores eMMC18 (`0x6100`).
- **Automatic JTAG Noise Recovery:** Verifies CRC32 of every RAM staging chunk (`512 KB` DDR4 or `64 KB` OCM fallback) before writing QSPI or eMMC; automatically retries up to **2 times** if `RAM_CRC_MISMATCH` occurs.
- **Windows Sleep Prevention:** Uses RAII `SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)` while flashing and restores normal power state on finish, abort, or exit.

### Protected `.flash` Firmware Package Workflow
- **Single-File `.flash` Input (Operator UI):** Operator selects a single `.flash` package (raw `BOOT.bin` + `fsbl.elf` folder mode is intentionally removed from the UI). Displays only filename, valid status (+ manifest version), file size, **Last Modified** timestamp, and **MD5** checksum — never exposes internal filenames or temp paths.
- **Zero External Crypto Libraries:** Uses native Windows 10/11 CNG (`bcrypt.dll`) for **PBKDF2-HMAC-SHA256 + AES-256-GCM** (authenticated 64-byte header + `.tar.gz` payload) and built-in `C:\Windows\System32\tar.exe` (with path-traversal checks).
- **Zero-Leak Temp Lifecycle:** Default team key is compile-time obfuscated (never plaintext in `K26Flasher.exe`) and wiped with `SecureZeroMemory`. Decrypted temp files live only inside an isolated `QTemporaryDir` during active operations and are zero-overwritten & deleted immediately on completion, abort, invalid file, or exit.

### Operator Safety, Diagnostics & Production Logging
- **VS Code Dark+ UI (Qt Designer `.ui` + `theme.qss`):** Visual Qt Creator forms (`MainWindow.ui`, `UartMonitorWidget.ui`, `DriverSetupDialog.ui`) paired with a single centralized stylesheet (`src/resources/theme.qss`) using authentic VS Code Windows typography (`Segoe UI` + `Consolas`) and WCAG AAA contrast (`#9CDCFE` completed statuses, `#E2C08D` animated running indicator).
- **Streamlined Connection Bar:** Unified `Port (COM / JTAG)` dropdown automatically refreshes available COM ports and JTAG driver status whenever opened while disconnected (no manual Refresh button), auto-opens the integrated **UART Console** (`115200 8N1`), and locks the COM selector once JTAG is connected (unlocks on **Disconnect**).
- **USB Hot-Plug (`WM_DEVICECHANGE`):** Auto-refreshes COM ports and JTAG driver status on USB plug/unplug and cleanly disconnects UART if a cable is unplugged.
- **Safe 1-Click JTAG Driver Installer (Interface 0 Only):** Bundles standalone `wdi-simple.exe` (`348 KB`, Windows 10/11 Inbox WinUSB) strictly locked to `--type 0 --vid 0x0403 --pid <6011|6010> --iid 0` so UART COM ports (Interface 1/2/3) are never altered. Official Zadig remains available as manual fallback.
- **Single Instance Lock:** Win32 Named Mutex + `QLocalServer` IPC prevents opening a 2nd window (avoiding COM/JTAG conflicts) and brings the existing window to the front.
- **Diagnostic Tools (`Tools` menu):**
  - **Test JTAG Connection:** Reads XCK26 IDCODE and hardware strap boot mode.
  - **Verify Flash Only (CRC32):** Verifies QSPI offset `0x200000` read-only without erasing/writing.
  - **Erase QSPI Flash...:** Erases QSPI from offset `0x200000` to `0xFF` (with confirmation dialog).
  - **Advanced JTAG / UART Settings...:** Sorted ascending JTAG clock (`1 / 2 / 5 / 10 MHz`), UART baud (`9600 .. 921600`), and adapter presets.
- **Daily CSV Production Logs & `.txt` Log Export:** Auto-appends PASS/FAIL records to `%APPDATA%\K26Flasher\logs\flash_history_YYYY-MM-DD.csv` with quick **Open Logs Folder** access; both **UART Console** and **Flash Log** export cleanly to `.txt` files.
- **Actionable Error Hints:** Translates low-level JTAG/QSPI errors into clear operator remediation steps.

---

## Repository Structure (What to Push vs. What `.gitignore` Excludes)

### Push to GitHub (~456 KB total, 69 files — source code, scripts & tests only)

| Path | Description |
|---|---|
| `CMakeLists.txt` | Root CMake build definition (`k26flasher_core`, `k26flasher_ui`, `K26Flasher`, CTest) |
| `README.md` | Project overview, build guide, and team documentation |
| `AGENTS.md` | Technical onboarding & invariant handbook for AI coding agents |
| `.gitignore` | Excludes `.tools/`, `build/`, `staging/`, `dist/`, IDE files, logs, and firmware blobs |
| `src/` | C++17 / Qt 6 application source (`core/`, `ui/` with Qt Designer `.ui` forms, `resources/` with `theme.qss`, `main.cpp`) |
| `target_flasher/` | Bare-metal AArch64 ZynqMP GQSPI flasher (`src/`, `linker.ld`, `Makefile`, prebuilt 10.7 KB `bin/k26_qspi_flasher.elf`) |
| `openocd/` | OpenOCD FT4232H/FT2232H interface configs, `target_k26_zynqmp.cfg`, and `k26_procs.tcl` |
| `tests/` | 6 automated Qt Test / CTest suites (45 test cases) |
| `scripts/` | Build, toolchain bootstrap, packaging, and R&D `.flash` pack/unpack scripts |
| `installer/` | Inno Setup installer definition (`K26Flasher.iss`) |
| `docs/` | Operator quick-start guide (`USER_GUIDE.md`, bundled into installer) & R&D Qt6/`.flash` guide (`DEV_QT6_AND_PACKAGING_GUIDE.md`, excluded from installer) |

### Do NOT Push (Already Excluded by `.gitignore`)
- `.tools/` (~2.55 GB portable Qt, MinGW, CMake, Ninja, AArch64 GCC, OpenOCD, libwdi, Zadig, Inno Setup, Python)
- `build/`, `staging/`, `target_flasher/build/` (compiled build/staging artifacts)
- `dist/` (`K26Flasher-Setup-1.0.0.exe` — publish via **GitHub Releases**, not git commits)
- `.vscode/`, `.idea/`, `.vs/`, `*.user`, `*.log`, `*.flash`, `BOOT.bin`, `fsbl.elf`

---

## Building & Packaging From Scratch (Windows 10/11 x64)

No global IDE, Qt, MinGW, or Vivado install is required. All portable build tools are downloaded locally into `.tools\`.

```powershell
# 1. One-time bootstrap of portable build toolchains into .tools\
powershell -ExecutionPolicy Bypass -File scripts\setup_devtools.ps1

# 2. (Optional — required only if target_flasher/src/ was modified)
#    Compile bare-metal AArch64 helper -> target_flasher\bin\k26_qspi_flasher.elf
powershell -ExecutionPolicy Bypass -File scripts\build_flasher.ps1

# 3. Compile standalone Windows Inbox WinUSB driver installer -> .tools\wdi-simple\wdi-simple.exe
powershell -ExecutionPolicy Bypass -File scripts\build_wdi_simple.ps1

# 4. Build K26Flasher.exe (Release) & run all 6 automated CTest suites
powershell -ExecutionPolicy Bypass -File scripts\build_app.ps1 -Clean

# 5. Stage runtime (< 100 MB check) & compile dist\K26Flasher-Setup-1.0.0.exe
powershell -ExecutionPolicy Bypass -File scripts\package_installer.ps1
```

---

## R&D `.flash` Packaging Workflow (Internal Use Only)

See the detailed Vietnamese step-by-step guide in [`docs/DEV_QT6_AND_PACKAGING_GUIDE.md`](docs/DEV_QT6_AND_PACKAGING_GUIDE.md) for Qt 6 Creator project setup and `.flash` packaging/verification.

```powershell
# Pack a QSPI .flash package (KV260 / custom QSPI):
powershell -ExecutionPolicy Bypass -File scripts\pack_flash.ps1 `
    -InputDir .\my_qspi_release `
    -OutputFile .\K26_QSPI_v1.0.flash `
    -Version "1.0.0" -Target qspi

# Pack an eMMC .flash package (Production K26C/K26I SOM, SD0):
powershell -ExecutionPolicy Bypass -File scripts\pack_flash.ps1 `
    -InputDir .\my_emmc_release `
    -OutputFile .\K26_eMMC_v2.0.flash `
    -Version "2.0.0" -Target emmc

# Or drag-and-drop onto scripts\pack_flash.bat (QSPI) or scripts\pack_flash_emmc.bat (eMMC)

# Unpack a .flash package back to BOOT.bin + fsbl.elf + manifest.json (requires password):
powershell -ExecutionPolicy Bypass -File scripts\unpack_flash.ps1 `
    -InputFile .\K26_eMMC_v2.0.flash `
    -OutputDir .\unpacked
```

---

## Automated Test Suites (6/6 CTest — 45 Cases)

| Suite | File | Scope |
|---|---|---|
| `TargetFlasherCTest` | `tests/test_target_flasher_c.cpp` | Host simulation of ZynqMP GQSPI FIFO + Micron MT25QU512: offset `0x200000` & `0x01000000`, BP auto-unlock & `WP#` lock, FSR error detection, CRC32 |
| `FirmwareValidatorTest` | `tests/test_firmware_validator.cpp` | IEEE CRC32, streaming file CRC32, folder scan, ELF64 AArch64 header validation |
| `OpenOcdClientTest` | `tests/test_openocd_client.cpp` | Ephemeral local port, `\x1a` Tcl framing, unsigned 32-bit R/W, `ERR:` propagation, instant abort |
| `FlashControllerTest` | `tests/test_flash_controller.cpp` | Full 8-step flash at `0x200000` (DDR & OCM), `0x0..0x1FFFFF` preservation, 2x RAM CRC retry, `Test JTAG`, Verify-Only, Erase-Only, `.flash` E2E + temp wipe, CSV logger, `SleepPreventGuard`, `wdi-simple` `--iid 0`, friendly hints |
| `UiComponentsTest` | `tests/test_ui_components.cpp` | UART ANSI/NUL sanitizer, `StepChecklistWidget` colors/animation/bounds, `zadig.ini`, `DriverSetupDialog`, `.flash`-only `MainWindow`, VS Code font/theme consistency, dropdown auto-refresh & JTAG COM lock, optional live visual E2E walkthrough |
| `FlashPackageTest` | `tests/test_flash_package.cpp` | Obfuscated key & `secureZero`, AES-256-GCM tamper/wrong-key checks, pack→inspect→wipe, PowerShell `pack_flash.ps1`/`unpack_flash.ps1` cross-compat, `SingleInstanceGuard` lock & activation IPC |

---

## Pushing Clean Source Code to GitHub (First Time)

```powershell
git init
git status                  # Confirm .tools/, build/, staging/, dist/ are NOT listed
git add .
git commit -m "Initial commit: K26 SOM QSPI Flasher v1.0.0"
git branch -M main
git remote add origin https://github.com/<your-org>/<your-private-repo>.git
git push -u origin main
```

Upload `dist\K26Flasher-Setup-1.0.0.exe` as an asset under **GitHub Releases** when distributing to production PCs.
