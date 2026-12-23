# AGENTS.md — Onboarding & Engineering Handbook for AI Coding Agents

This document is the authoritative entry point for any AI coding agent (Antigravity, Claude Code, Codex, Cursor, Gemini CLI, etc.) joining the **K26 SOM QSPI Flasher** repository. Read this completely before making code or packaging changes.

---

## 1. Project Mission & Non-Negotiable Constraints

**Goal:** Maintain a standalone Windows 10/11 (x64) **C++17 + Qt 6 Widgets** desktop application that flashes AMD/Xilinx **Kria K26 SOM / KV260** onboard **512 Mb (64 MB) QSPI NOR Flash** (`MT25QU512` / `MT25QL512`, offset `0x00200000`) AND Production **K26C/K26I 16 GB Onboard eMMC** (`SD0 0xFF160000`, 1.8V 8-bit, MBR + FAT32 Partition 1 `/BOOT.BIN` at `LBA 3144`) via USB JTAG/UART with **automatic hardware Boot Mode detection** (`CRL_APB.BOOT_MODE_POR 0xFF5E0204`), **Board Power OFF protection (`K26_BOARD_POWER_OFF`)**, and **target mismatch blocking on Start Flash** — **without installing Vivado or Vitis**.

**Hard Constraints (NEVER Violate):**
1. **NO `pmufw.elf` flow:** The team explicitly does not use PMUFW in this flow. Flashing uses only `BOOT.bin` + `fsbl.elf` (Cortex-A53 AArch64 Non-Secure) bundled inside a `.flash` package.
2. **Size Budget `< 100 MB`:** Both the uncompressed installed footprint (`staging/K26Flasher`, currently `~40.2 MB`) and single Windows installer (`dist/K26Flasher-Setup-1.0.0.exe`, currently `~17.1 MB`) MUST remain strictly `< 100 MB`. Do **not** add OpenSSL, libarchive, or unused Qt modules — use Windows native CNG (`bcrypt.dll`) and built-in `C:\Windows\System32\tar.exe`.
3. **Zero Vivado/Vitis/Dev-Tool Runtime Dependency:** Target factory PCs only have stock Windows 10/11 (`PATH="C:\Windows\System32;C:\Windows"`).
4. **Encrypted `.flash`-Only Operator UI:** Raw Folder (`BOOT.bin` + `fsbl.elf`) mode was intentionally removed from `MainWindow` and `AppSettings`. Do not re-add it unless explicitly requested.
5. **Secrecy of Encryption Internals & Default Key:**
   - **NEVER** store the default `.flash` password in plaintext anywhere in `src/` (it is compile-time obfuscated in `src/core/FlashPackage.cpp` using a volatile loop and wiped via `SecureZeroMemory`).
   - **NEVER** expose encryption algorithms (`AES-256-GCM`, `PBKDF2`), key/password wording, or temporary directory paths in `src/ui/*`, `Help -> About`, status bar, Flash Logs, or `docs/USER_GUIDE.md`.
   - **NEVER** bundle `scripts/pack_flash.ps1`, `scripts/pack_flash.bat`, `scripts/unpack_flash.ps1`, or `docs/DEV_QT6_AND_PACKAGING_GUIDE.md` into `staging/` or `dist/K26Flasher-Setup-1.0.0.exe`.
6. **Target QSPI Offset `0x00200000`:** `FlashController::kDefaultFlashOffset = 0x00200000U` (2 MB, 64 KB sector aligned). Preserves `0x000000..0x1FFFFF` (KV260 Image Selector) so testing works directly on KV260 starter kits.
7. **Driver Safety (`--iid 0`):** 1-click driver setup (`wdi-simple.exe`) MUST stay strictly locked to `--type 0 --vid 0x0403 --pid <0x6011|0x6010> --iid 0` so FTDI UART COM ports (Interface 1/2/3) are never touched. Keep Zadig as manual fallback.
8. **UI Theme, Qt Designer Forms & Language:** English UI styled in authentic **VS Code Dark+** (`#1E1E1E` base, `#252526` cards, `#323233` menu bar, `#007ACC` accents/status bar, `'Segoe UI'` workbench font + `'Consolas'` terminal/metadata font, WCAG AAA `#9CDCFE` Done text with `#3794FF` `✔`, warm `#E2C08D` Running state with animated dots). All global QSS lives in `src/resources/theme.qss` (loaded via `ThemeLoader.h` / `ui_theme.qrc`), and main window / UART console / Driver dialog layouts live in Qt Designer `.ui` files (`CMAKE_AUTOUIC ON`) for visual editing in Qt Creator. Keep Step 1 titled `"Connect JTAG"` and Step 3 titled `"Load & Run FSBL"` (avoid OpenOCD / PSU Init jargon in operator checklist). Keep `Save Log...` strictly `.txt`-only, auto-refresh COM/JTAG dropdown on popup open (no manual `Refresh` button), and lock COM selection while connected to JTAG.

---

## 2. Complete Architecture & Codebase Map

```text
LoadCode2CPU/
├── CMakeLists.txt                   # Builds k26flasher_core, k26flasher_ui (AUTOUIC), K26Flasher.exe, CTest
├── target_flasher/                  # Bare-metal AArch64 QSPI & eMMC flashers executed in OCM (0xFFFC0000)
│   ├── linker.ld                    # OCM layout + 4 KB page alignment (-z max-page-size=0x1000)
│   ├── Makefile                     # Compiles BOTH ELFs with aarch64-none-elf-gcc (-mstrict-align -Wall -Wextra -Werror)
│   ├── bin/k26_qspi_flasher.elf     # Prebuilt ~10.8 KB QSPI ELF embedded into K26Flasher.exe via Qt RCC
│   ├── bin/k26_emmc_flasher.elf     # Prebuilt ~11.8 KB eMMC ELF embedded into K26Flasher.exe via Qt RCC
│   └── src/
│       ├── start.S                  # EL3/EL2/EL1 startup, double D-cache clean+invalidate, stack setup
│       ├── mailbox.h                # QSPI OCM Mailbox ABI ("K26F", 0xFFFE0000) & error codes (K26_ERR_*)
│       ├── mailbox_emmc.h           # eMMC OCM Mailbox v2 ABI ("K26E", 0xFFFE0000, LBA 512B) & K26_EMMC_ERR_*
│       ├── gqspi.h / gqspi.c        # ZynqMP GQSPI driver (0xFF0F0100) + K26_HOST_TEST MMIO hook
│       ├── qspi_nor.h / qspi_nor.c  # Micron 4-byte NOR driver, soft reset, BP unlock (0x7C), FSR check
│       ├── sdhci.h / sdhci.c        # ZynqMP SD0 Arasan SDHCI 3.0 driver (0xFF160000, 1.8V 8-bit PIO) + K26_HOST_TEST
│       ├── emmc.h / emmc.c          # JEDEC eMMC 5.1 driver, EXT_CSD[179]=0x00 auto-clear, CMD25/18/35-38, WP check
│       ├── crc32.h / crc32.c        # IEEE 802.3 CRC32 (matches host FirmwareValidator)
│       ├── main.c                   # QSPI mailbox command loop (INIT, ERASE, PROGRAM, VERIFY)
│       └── main_emmc.c              # eMMC mailbox command loop (INIT, ERASE, PROGRAM, VERIFY)
├── openocd/scripts/
│   ├── interface_kv260_ft4232h.cfg  # FT4232H (0403:6011) Channel A JTAG (ftdi layout_init 0x0008 0x002b)
│   ├── interface_ft2232h.cfg        # FT2232H (0403:6010) Channel A JTAG
│   ├── target_k26_zynqmp.cfg        # XCK26 DAP + AXI MEM-AP + deferred Cortex-A53 #0
│   └── k26_procs.tcl                # k26_is_valid_xilinx_id, k26_probe_jtag (K26_BOARD_POWER_OFF guard),
│                                    # k26_force_jtag_boot, k26_load_and_run_fsbl, k26_load_and_run_flasher,
│                                    # k26_restore_qspi_boot (0x2100), k26_restore_emmc_boot (0x6100)
├── src/
│   ├── main.cpp                     # SingleInstanceGuard, Fusion + VS Code Dark+ QPalette, MainWindow
│   ├── resources/                   # resources.qrc (both ELFs + app.ico), ui_theme.qrc, theme.qss, app.rc
│   ├── core/
│   │   ├── FlashPackage.h/.cpp      # .flash CNG AES-256-GCM + PBKDF2-HMAC-SHA256 + manifest.target (qspi|emmc) + RAII wipe
│   │   ├── Fat32BootImageBuilder.*  # Pure C++17 MBR (LBA 0) + 260 MB FAT32 (66,424 clusters) + /BOOT.BIN @ LBA 3144
│   │   ├── FirmwareValidator.h/.cpp # BOOT.bin XLNX/size (64 MB QSPI / 250 MB eMMC)/CRC32 & ELF64 AArch64 validator
│   │   ├── FlashController.h/.cpp   # Unified 8-step QSPI/eMMC router, Connect silicon probe, K26_BOARD_POWER_OFF,
│   │   │                            # Step 1 mismatch double-defense, 2x CRC retry, SleepGuard, friendly hints
│   │   ├── OpenOcdClient.h/.cpp     # Ephemeral-port OpenOCD process manager & \x1a Tcl RPC client
│   │   ├── FtdiProfile.h/.cpp       # FTDI preset config & portable runtime path resolver (AppPaths)
│   │   ├── DriverHelper.h/.cpp      # SetupAPI USB probe, wdi-simple Interface 0 installer, Zadig fallback
│   │   ├── SingleInstanceGuard.*    # Win32 CreateMutexW + QLocalServer IPC activation
│   │   ├── SystemGuard.h/.cpp       # RAII Win32 SetThreadExecutionState sleep guard
│   │   ├── FlashHistoryLogger.*     # Daily RFC-4180 CSV logger (%APPDATA%/K26Flasher/logs/)
│   │   └── AppSettings.h/.cpp       # Persistent settings.ini (QStandardPaths::AppConfigLocation)
│   └── ui/
│       ├── PortComboBox.h           # Promoted QComboBox: auto-refreshes COM/JTAG on popup when disconnected
│       ├── ThemeLoader.h            # Q_INIT_RESOURCE(ui_theme) + :/styles/theme.qss loader for static UI lib
│       ├── MainWindow.h/.cpp/.ui    # Qt Designer form: unified COM/JTAG bar (no Refresh btn, locks COM on
│       │                            # JTAG connect), WM_DEVICECHANGE hot-plug, .flash card, 8-step progress,
│       │                            # UART/Flash Log tabs (.txt export), Tools/Help dialogs
│       ├── StepChecklistWidget.*    # Promoted 8-row status, WCAG AAA colors & animated-dots timer checklist
│       ├── UartMonitorWidget.*      # Qt Designer .ui + QSerialPort console (ANSI/NUL sanitizer, TX, .txt save)
│       └── DriverSetupDialog.*      # Qt Designer .ui: 1-Click Interface 0 WinUSB setup + Zadig fallback
├── tests/                           # 6 CTest suites (45 QTest cases)
├── scripts/
│   ├── setup_devtools.ps1           # One-time portable toolchain installer into .tools\
│   ├── build_flasher.ps1            # Builds target_flasher\bin\k26_qspi_flasher.elf
│   ├── build_wdi_simple.ps1         # Builds standalone Windows Inbox WinUSB wdi-simple.exe (348 KB)
│   ├── build_app.ps1                # CMake + Ninja Release build + ctest
│   ├── package_installer.ps1        # Stages Qt/OpenOCD/tools (< 100 MB) + builds Inno Setup .exe
│   ├── pack_flash.ps1 / .bat        # [R&D ONLY] Packs BOOT.bin + fsbl.elf + manifest.json -> .flash
│   └── unpack_flash.ps1             # [R&D ONLY] Decrypts & extracts .flash (requires password)
├── installer/K26Flasher.iss         # Inno Setup 7 script (LZMA2/ultra64, x64, per-user or admin)
└── docs/
    ├── USER_GUIDE.md                # Operator guide bundled into the installer (no crypto jargon!)
    └── DEV_QT6_AND_PACKAGING_GUIDE.md # [R&D ONLY] Qt6 project setup & .flash packaging guide (excluded from installer)
```

---

## 3. Hard-Won Technical Invariants (Do Not Regress!)

1. **ZynqMP GQSPI Hardware FIFO (`target_flasher/src/gqspi.c`):**
   - `TX_THRESH` MUST be `32` words and `gqspi_tx()` MUST poll true `TXFULL` (`0x08`, bit 3), **never** threshold-based `TXNOTFULL` (`0x04`). Polling `TXNOTFULL` with `TX_THRESH=1` deadlocks transfers `> 4` bytes.
   - Always keep `K26_HOST_TEST` MMIO hooks intact so `test_target_flasher_c.cpp` compiles and tests the real C drivers directly on the host.
2. **Micron Block Protection Unlock (`target_flasher/src/qspi_nor.c`):**
   - Before erasing/writing, `qspi_nor_unlock_bp()` checks `(rdsr() & 0x7CU) != 0U`, sends `WREN (0x06)` + `WRSR (0x01, 0x00)`, polls ready, and returns `K26_ERR_BP_UNLOCK_FAIL (12)` if hardware `WP#` keeps BP bits set.
3. **ARMv8 Bare-Metal Startup & Alignment (`target_flasher/src/start.S`, `Makefile`, `scripts/build_flasher.ps1`):**
   - Clean+invalidate D-cache BOTH before AND after clearing `SCTLR_ELx.{M,C,I}`, followed by `ic iallu; dsb sy; isb`.
   - **MUST compile with `-mstrict-align`:** Because `start.S` disables the MMU (`SCTLR_EL3.M = 0`), ARMv8 defaults all RAM accesses to `Device-nGnRnE` memory where any compiler-emitted unaligned load/store triggers a Synchronous Alignment Fault and hangs Cortex-A53. Never remove `-mstrict-align` from `scripts/build_flasher.ps1` or `target_flasher/Makefile` (applies to QSPI and any future eMMC bare-metal flasher).
   - Link with `-Wl,-z,max-page-size=0x1000 -Wl,--no-warn-rwx-segments` to keep ELF `~10.8 KB` instead of `71 KB`.
4. **OpenOCD 0.12 JimTcl Rules, KV260 FTDI Layout & ZynqMP Reset Sequence (`openocd/scripts/`):**
   - **JimTcl `catch { ... }` Rule (CRITICAL):** NEVER place `return ...` *inside* an `if {[catch { ... } err]}` block in `openocd/scripts/k26_procs.tcl`. In OpenOCD's JimTcl, `return` inside `catch` returns status code `2` (`TCL_RETURN` != `0`), which makes `if {[catch ...]}` treat normal success as an error (`ERR: ...: OK`). Always assign `set out ...` inside `catch` and execute `return $out` / `return "OK"` **after** the `if {[catch ...]}` block!
   - **KV260 FT4232H JTAG Buffer (`interface_kv260_ft4232h.cfg`):** MUST use `ftdi layout_init 0x0008 0x002b` (drives `ADBUS5` low as output to enable the KV260 onboard FT4232H JTAG buffer). Do not revert to `0x0088 0x008b` + `nSRST 0x0020`.
   - Force JTAG mode: clear sticky `CSU_MULTI_BOOT (0xFFCA0010) = 0`, `BOOT_MODE_USER (0xFF5E0200) = 0x0100`, RMW `CRL_APB.RESET_CTRL (0xFF5E0218) |= 0x10`.
   - Before loading `k26_qspi_flasher.elf`, halt A53 #0 cleanly and pulse `ACPU0_PWRON_RESET | APU_L2_RESET | ACPU0_RESET` (`0xFD1A0104 |= 0x501`) via `k26_park_and_halt_a53_0 1` so Cortex-A53 #0 and L1/L2 cache tags reset cleanly to EL3 while keeping FSBL's PLLs/DDR4/MIO/GQSPI alive.
   - Restore QSPI32 boot: clear sticky `CSU_MULTI_BOOT (0xFFCA0010) = 0`, `BOOT_MODE_USER = 0x2100`, RMW `RESET_CTRL |= 0x10`.
5. **`.flash` Binary Format (Must Match Between `FlashPackage.cpp`, `pack_flash.ps1`, and `unpack_flash.ps1`):**
   - `0x00..0x07` (`8 B`): Magic `"K26FLSH\0"`
   - `0x08..0x0B` (`4 B`): Version = `1` (uint32 LE)
   - `0x0C..0x0F` (`4 B`): PBKDF2-HMAC-SHA256 iterations = `100000` (uint32 LE)
   - `0x10..0x1F` (`16 B`): Random Salt
   - `0x20..0x2B` (`12 B`): Random Nonce
   - `0x2C..0x2F` (`4 B`): Flags = `0` (uint32 LE) -> **Bytes `0x00..0x2F` (`48 B`) are contiguous GCM AAD**
   - `0x30..0x3F` (`16 B`): GCM Auth Tag
   - `0x40..EOF`: AES-256-GCM encrypted `.tar.gz` (`BOOT.bin`, `fsbl.elf`, optional `manifest.json`).
6. **Windows Named Pipes in `SingleInstanceGuard.cpp`:**
   - `QLocalSocket::connectToServer()` MUST use `QIODevice::ReadWrite` (NOT `WriteOnly` — Qt 6 calls `SetNamedPipeHandleState` on Windows, which fails with `ERROR_ACCESS_DENIED` on `WriteOnly`).
7. **Qt 6.8.3 MinGW Packaging (`scripts/package_installer.ps1`):**
   - Qt 6.8.3 requires **MinGW 13.1.0** (`mingw1310_64`).
   - Do **not** rely on `windeployqt.exe` inside sandboxed Windows environments (it can fail with `qtpaths 0xC0000142`); `package_installer.ps1` copies the exact verified DLL + plugin manifest + `qt.conf`.
   - Always set an explicit dark `QPalette` in `src/main.cpp` AND avoid CSS border-triangle hacks on `QComboBox::down-arrow` (let Fusion draw its native crisp arrow).

---

## 4. Step-by-Step Onboarding Workflow for New Agents

### Step 1: Bootstrap Environment (Only Once Per Fresh Clone)
```powershell
powershell -ExecutionPolicy Bypass -File scripts\setup_devtools.ps1
powershell -ExecutionPolicy Bypass -File scripts\build_wdi_simple.ps1
```
*(If `.tools\` already exists in the workspace, skip Step 1 — all builds and tests run 100% offline/sandboxed.)*

### Step 2: Build & Run All Automated Tests
```powershell
# Only needed if you modified target_flasher/src/*:
powershell -ExecutionPolicy Bypass -File scripts\build_flasher.ps1

# Build C++ app + tests (Release / Ninja) & run all 6 CTest suites:
powershell -ExecutionPolicy Bypass -File scripts\build_app.ps1 -Clean
```
Every commit must compile with **zero warnings** (`-Wall -Wextra`) and pass **100% of CTest (6/6 suites)**.

### Step 3: Visual UI Audit (Required After Any UI / Theme Change)
Capture live Windows screenshots using the built-in test hooks and inspect the PNGs visually:
```powershell
$env:PATH = "$PWD\.tools\qt\6.8.3\mingw_64\bin;$PWD\.tools\qt\Tools\mingw1310_64\bin;$env:PATH"
$env:QT_PLUGIN_PATH = "$PWD\.tools\qt\6.8.3\mingw_64\plugins"
$env:QT_QPA_PLATFORM = "windows"

# Quick single main-window screenshot:
$env:K26_SCREENSHOT_OUT = "$env:TEMP\k26_ui_preview.png"
.\build\tests\test_ui_components.exe testMainWindowSimplifiedFlowAndFirmwareDetection

# Full 7-step E2E visual walkthrough (wrong key, load .flash, Test JTAG, mid-flash retry, PASS, Verify-Only, Erase-Only):
$env:K26_E2E_VISUAL_DIR = "$env:TEMP\k26_e2e_shots"
.\build\tests\test_ui_components.exe testEndToEndCompressedFlashVisualWalkthrough
```

### Step 4: Package & Run Pre-Release Security / Clean-PATH Verification
```powershell
# 1. Stage runtime & build dist\K26Flasher-Setup-1.0.0.exe (enforces < 100 MB budget)
powershell -ExecutionPolicy Bypass -File scripts\package_installer.ps1

# 2. Verify zero plaintext key in binary, zero R&D scripts in staging, zero crypto wording in UI/docs,
#    and clean-PATH launch + multi-process Single Instance lock:
$env:PATH = "C:\Windows\System32;C:\Windows"
$stage = "$PWD\staging\K26Flasher"
& "$stage\openocd\bin\openocd.exe" -s "$stage\openocd\scripts" -f interface_kv260_ft4232h.cfg -f target_k26_zynqmp.cfg -f k26_procs.tcl -c shutdown
& "$stage\tools\wdi-simple.exe" --help
```
Check that:
- `dist\K26Flasher-Setup-1.0.0.exe` and `staging\K26Flasher` are both `< 100 MB`.
- `staging\K26Flasher` contains **zero** `pack_flash*` / `unpack_flash*` files.
- `staging\K26Flasher\K26Flasher.exe` contains **zero** plaintext occurrences (ASCII or UTF-16) of the default team key.
- `src/ui/*.cpp` and `docs/USER_GUIDE.md` contain **zero** encryption algorithm/key terminology (`AES`, `GCM`, `PBKDF2`, `encrypt`, `decrypt`, `password`).
