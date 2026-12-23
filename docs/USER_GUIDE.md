# K26 SOM Flasher — Quick Start Guide

This guide explains how to flash `.flash` firmware packages into an **AMD Kria K26 SOM / KV260 Starter Kit** (**QSPI NOR Flash** or **Onboard eMMC**) on any Windows 10/11 PC **without installing Vivado or Vitis**.

---

## Supported K26 SOM Boot Memories (Auto-Detected)

The app automatically detects the board's hardware Boot Mode when you click **Connect**:

- **QSPI NOR Flash (`QSPI32 0x2` / `QSPI24 0x1`):** Onboard 512 Mb (64 MB) Quad-SPI NOR (`MT25QU512` / `MT25QL512`, 64 KB sector, 4-byte addressing, target offset **`0x00200000`** — keeps `0x000000..0x1FFFFF` intact for KV260 testing).
- **Onboard eMMC (`eMMC 0x6` — Production K26C/K26I SOM):** Onboard 16 GB JEDEC eMMC 5.1 (`SD0`, 1.8V 8-bit, User Data Area MBR + FAT32 Partition 1 `/BOOT.BIN` at `LBA 3144`).

---

## Step 1: Power ON & Connect the Board (USB Hot-Plug Supported)

1. Connect the USB cable from your PC to the KV260 / K26 carrier board **and turn ON 12V board power**.
   - The app automatically detects USB plug/unplug events (`WM_DEVICECHANGE`) and refreshes the COM port list and JTAG driver status automatically.
2. In the top **Port (COM / JTAG)** bar, click the port dropdown list (it refreshes available COM ports and JTAG status automatically when opened), select the board's COM port, and click **Connect**.
   - The app probes the K26 chip over JTAG to verify board power and read the hardware **Boot Mode** (`QSPI32 (0x2)` or `eMMC (0x6)`).
   - **Board Power OFF Protection:** If the USB cable is plugged in but 12V board power is OFF, the badge displays **`USB JTAG OK — Board Power OFF`** and keeps the **Connect** button ready. Turn ON 12V board power and click **Connect** again.
   - When the board responds, the app opens **UART Console** (115200 8N1, zero setup), locks the COM port selector so it cannot be changed accidentally while connected, and shows the detected Boot Mode.
   - Click **Disconnect** before swapping to another board (disconnecting clears the cached Boot Mode so the next **Connect** always detects fresh from the new board).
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
2. Check the package target badge (**`[QSPI]`** or **`[eMMC]`**), **Modified** timestamp, and **MD5** checksum to confirm you selected the right release version.
   - If the selected file is not a valid `.flash` package, the app rejects it and asks you to select another file.

## Step 4: Flash & Watch Boot Output

1. Click **Start Flash** (do not unplug USB or turn off power while flashing).
   - **Target Mismatch Protection:** If the connected board's Boot Mode (`QSPI` vs `eMMC`) does not match the selected `.flash` package, the app blocks flashing immediately and asks you to choose the matching `.flash` file.
   - **QSPI Mode:** Unlocks QSPI Block Protection if needed, programs offset `0x00200000`, verifies full CRC32 readback, and restores QSPI32 boot.
   - **eMMC Mode:** Configures eMMC User Data Area (`EXT_CSD[179] = 0x00`), writes MBR + FAT32 Partition 1 + `/BOOT.BIN`, verifies CRC32 of MBR, FAT32 metadata, and `/BOOT.BIN`, and restores eMMC18 boot.
   - Automatically prevents Windows sleep during flashing and retries chunks automatically if JTAG noise occurs.
2. Watch the progress bar and 8-step checklist until the **PASS** banner appears.
3. The app automatically switches to the **UART Console** tab so you can immediately see the K26 SOM booting.
   - Click **Save Log...** in either **UART Console** or **Flash Log** to export the console output as a `.txt` file.

---

## Diagnostic & Maintenance Modes (`Tools` Menu)

- **Tools → Test JTAG Connection:** Checks JTAG wiring, reads the **XCK26 IDCODE**, and reports the hardware strap boot mode.
- **Tools → Verify QSPI Flash / eMMC Only (CRC32):** Reads back target memory and compares its CRC32 against the selected `.flash` package without erasing or modifying contents.
- **Tools → Erase QSPI Flash... / Erase eMMC User Area...:** Erases QSPI from offset `0x200000` (16 MB / 32 MB / remaining) or eMMC User Area (64 MB / 256 MB / Full `CMD38` + clears MBR/VBR) to re-test blank-board flashing.
- **Tools → Open Flash Logs Folder...:** Opens daily CSV production flash history at `%APPDATA%\K26Flasher\logs\flash_history_YYYY-MM-DD.csv`.
- **Tools → Advanced JTAG / UART Settings...:** Adjust JTAG clock (`1 / 2 / 5 / 10 MHz`), UART baud (`9600 .. 921600`), or custom `.cfg`.

---

## Troubleshooting

- **USB JTAG OK — Board Power OFF:** USB cable is detected, but 12V board power is OFF. Turn ON 12V carrier board power, wait 1 second, and click **Connect** again.
- **Boot Mode Mismatch:** The board hardware Boot Mode (`QSPI` vs `eMMC`) differs from the selected `.flash` package. Select the matching `[QSPI]` or `[eMMC]` `.flash` file.
- **JTAG driver missing:** Click **Install JTAG Driver** → **1-Click Install JTAG Driver (Interface 0)**.
- **Bad JEDEC ID / eMMC SD0 timeout:** Verify board power stability, confirm the board variant (KV260 QSPI vs Production K26C/K26I eMMC), and confirm the `.flash` package matches the board.
- **FSBL Timeout:** Power-cycle the board and verify the firmware package is built for K26 SOM (Cortex-A53 AArch64).
- **CRC32 Mismatch / JTAG Noise:** Use a shorter shielded USB cable or lower JTAG clock speed via **Tools → Advanced JTAG / UART Settings...**.
- **Write-Protected (`WP#` / eMMC WP):** Check hardware write-protect settings on the carrier board or SOM.
