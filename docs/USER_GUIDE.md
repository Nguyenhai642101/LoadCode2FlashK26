# K26 SOM QSPI Flasher — Quick Start Guide

This guide explains how to flash `.flash` firmware packages into an **AMD Kria K26 SOM / KV260 Starter Kit** at QSPI offset **`0x200000`** on any Windows 10/11 PC **without installing Vivado or Vitis**.

---

## K26 SOM QSPI Flash Overview

- **Memory Device:** Onboard 512 Mb (64 MB) Quad-SPI NOR Flash (`MT25QU512` / `MT25QL512`)
- **Sector / Page Size:** 64 KB sector erase / 256-byte page program (4-byte addressing)
- **Target Offset:** `0x00200000` (leaves `0x00000000..0x001FFFFF` intact for KV260 testing)

---

## Step 1: Connect the Board (USB Hot-Plug Supported)

1. Plug the USB cable from your PC into the KV260 / K26 carrier board and turn on power.
   - The app automatically detects USB plug/unplug events (`WM_DEVICECHANGE`) and refreshes the COM port list and JTAG driver status automatically.
2. In the top **Port (COM / JTAG)** bar, click the port dropdown list (it refreshes available COM ports and JTAG status automatically when opened), select the board's COM port, and click **Connect**.
   - This automatically opens the **UART Console** (115200 8N1, zero setup required), verifies the board's JTAG IC, and locks the COM port selector so it cannot be changed accidentally while connected (click **Disconnect** to unlock and choose another port).
   - Only one instance of `K26Flasher` runs at a time to prevent COM/JTAG USB port conflicts.

## Step 2: Install JTAG IC Driver (First Time Only — 1-Click Safe Interface 0)

If the app displays a red alert **"JTAG driver missing / JTAG port not detected"**:

1. Click **Install JTAG Driver**.
2. Click **1-Click Install JTAG Driver (Interface 0)** and allow Windows administrator access.
   - Installs Windows Inbox **WinUSB** strictly to **Interface 0 (`VID_0403&PID_6011/6010&MI_00`)**.
   - **Safe by design:** UART COM ports (Interface 1, 2, 3) are never modified.
3. Wait until the status banner shows **READY**, then close the dialog.

> **Manual Fallback (Zadig):** Only needed for non-standard carrier boards. Click **Manual (Zadig)...**, select **Interface 0 ONLY**, confirm **WinUSB**, and click **Replace Driver**.

## Step 3: Select Firmware Package (`.flash`)

1. Click **Select .flash File...** and choose the `.flash` package provided for your K26 board.
2. Verify the **Modified** timestamp and **MD5** checksum shown on screen to confirm you selected the correct release version.
   - If the selected file is not a valid `.flash` package, the app rejects it and asks you to select another file.

## Step 4: Flash & Watch Boot Output (Offset `0x200000`)

1. Click **Start Flash** (do not unplug USB or turn off power while flashing).
   - Programs QSPI Flash starting at offset **`0x00200000`**.
   - Automatically prevents Windows sleep during flashing, unlocks QSPI Block Protection before erasing/writing, and retries chunks automatically if JTAG noise occurs.
2. Watch the progress bar and 8-step checklist until the **PASS** banner appears.
3. The app automatically switches to the **UART Console** tab so you can immediately see the K26 SOM booting from QSPI flash.
   - You can click **Save Log...** in either **UART Console** or **Flash Log** to export the console output as a `.txt` file.

---

## Diagnostic & Maintenance Modes (`Tools` Menu)

- **Tools → Test JTAG Connection:** Quickly checks JTAG wiring, reads the **XCK26 IDCODE**, and reports the hardware strap boot mode.
- **Tools → Verify Flash Only (CRC32):** Reads QSPI Flash from offset `0x200000` and compares its CRC32 against the selected `.flash` package without erasing or modifying flash contents.
- **Tools → Erase QSPI Flash...:** Erases QSPI Flash starting from offset `0x200000` back to `0xFF` (16 MB / 32 MB / remaining flash) without overwriting `0x0..0x1FFFFF`.
- **Tools → Open Flash Logs Folder...:** Opens daily CSV production flash history at `%APPDATA%\K26Flasher\logs\flash_history_YYYY-MM-DD.csv`.
- **Tools → Advanced JTAG / UART Settings...:** Adjust JTAG clock (`1 / 2 / 5 / 10 MHz`), UART baud (`9600 .. 921600`), or custom `.cfg`.

---

## Troubleshooting

- **JTAG driver missing:** Click **Install JTAG Driver** → **1-Click Install JTAG Driver (Interface 0)**.
- **Board not detected / JTAG fail:** Verify carrier board power is ON, try another USB port/cable, and check the JTAG driver.
- **Bad JEDEC ID:** Verify board power stability and confirm the firmware package matches K26 SOM.
- **FSBL Timeout:** Power-cycle the board and verify the firmware package is built for K26 SOM (Cortex-A53 AArch64).
- **CRC32 Mismatch / JTAG Noise:** Use a shorter shielded USB cable or lower JTAG clock speed via **Tools → Advanced JTAG / UART Settings...**.
- **QSPI Block Protection / Write-Protected:** Check whether a hardware `WP#` jumper is set on the carrier board.
