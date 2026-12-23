# Kế hoạch Nâng cấp — K26 SOM Unified Flasher (Auto-Detect QSPI / eMMC theo Boot Mode)

> **Trạng thái:** Đã chốt đầy đủ yêu cầu kỹ thuật — lưu sẵn trong `plans/` để triển khai ngay sau khi kiểm chứng nạp QSPI qua JTAG trên mạch thật.  
> **Lưu ý phân phối:** Thư mục `plans/` chỉ phục vụ R&D nội bộ; `scripts/package_installer.ps1` không đóng gói thư mục này vào bộ cài xưởng.

---

## 1. Mục tiêu & Quy tắc thiết kế đã chốt

Nâng cấp trực tiếp từ app **K26 SOM QSPI Flasher** hiện tại (trên nền **Qt Designer `.ui` + `theme.qss`**, kích thước bộ cài & sau cài đặt `< 100 MB`, không dùng `pmufw.elf`, không cần Vivado/Vitis) thành **1 ứng dụng duy nhất tự động nhận diện Boot Mode phần cứng (QSPI hoặc eMMC)** và nạp đúng vào bộ nhớ tương ứng, chống tuyệt đối nạp nhầm firmware giữa 2 dòng mạch.

| # | Yêu cầu đã chốt | Thiết kế kỹ thuật tương ứng |
|---|---|---|
| **1** | **Phần cứng kéo cứng Boot Mode (không có công tắc gạt)** như KV260 | Mạch QSPI kéo cứng `MODE[3:0] = 0x2` (`QSPI32`) / `0x1` (`QSPI24`); mạch eMMC (Production K26C/K26I SOM, 16 GB eMMC onboard tại `SD0 0xFF160000`, MIO 13–22, 8-bit 1.8V) kéo cứng `MODE[3:0] = 0x6` (`eMMC18`). Đọc trực tiếp thanh ghi **`CRL_APB.BOOT_MODE_POR` (`0xFF5E0204 & 0xF`)** qua JTAG — hoạt động ngay cả với **K26 trắng 100% từ nhà máy**. |
| **2** | **Bấm `Connect` tự detect Boot Mode & hiển thị lên màn hình; `Connect` lại phải detect lại từ đầu** | - Khi bấm **`Connect`**: tạm hiển thị `"Probing K26 JTAG & Boot Mode..."` và chạy nền `k26_probe_jtag` (không đơ UI) để xác thực chip XCK26 đang có nguồn + đọc `BOOT_MODE_POR (0xFF5E0204)`. Chỉ khi XCK26 phản hồi hợp lệ mới chốt `Connected`, mở UART (nếu chọn COM), khóa `PortComboBox`, và hiển thị rõ Boot Mode lên màn hình (`Boot Mode: QSPI32 (0x2)` hoặc `Boot Mode: eMMC (0x6)`).<br>- Khi bấm **`Disconnect`** hoặc **rút cáp USB (`WM_DEVICECHANGE`)**: **xóa sạch cache** Boot Mode (`Unknown`), buộc phải detect lại khi bấm `Connect` lần sau (chống bug rút mạch cũ cắm mạch khác).<br>- **Phòng thủ kép:** Khi chạy Step 1 (`Connect JTAG`) lúc nạp, `FlashController` vẫn đọc lại `IDCODE` + `CSU_IDCODE` + `0xFF5E0204` trực tiếp từ phần cứng để chặn cả trường hợp tráo mạch hoặc tắt nguồn 12V mà không bấm Disconnect. |
| **3** | **Đối chiếu `target` trong file `.flash` với Boot Mode đã detect — chỉ báo lỗi khi bấm `Start Flash` + đã connect JTAG + đã detect được Boot Mode** | - Mỗi file `.flash` có trường `"target": "qspi"` hoặc `"target": "emmc"` trong `manifest.json` *(file `.flash` QSPI cũ chưa có trường `target` mặc định hiểu là `"qspi"` để tương thích ngược)*.<br>- **Không** báo lỗi lệch target khi mới chọn file `.flash` hay khi mới bấm `Connect`.<br>- **Chỉ kiểm tra & chặn không cho nạp kèm hộp thoại/banner báo lỗi rõ ràng khi đồng thời thỏa 3 điều kiện:** (1) người dùng bấm **`Start Flash`** *(hoặc `Verify Flash Only` / `Erase...`)*, (2) đã connect cổng JTAG, và (3) đã detect được Boot Mode mà **khác** với `target` trong file `.flash`. *(Nếu bấm `Start Flash` khi chưa bấm `Connect`, Step 1 tự connect JTAG + detect `0xFF5E0204`, nếu lệch target sẽ dừng ngay và báo cùng thông báo lỗi này).* |
| **4** | **Bảo vệ trường hợp IC JTAG ăn nguồn USB nhưng board K26 chưa cấp nguồn (Power OFF)** *(rất hay gặp trên KV260 / mạch FT4232H bus-powered)* | - Khi cắm USB mà chưa cắm nguồn 12V cho KV260/K26, Windows vẫn nhận `FT4232H` (`ReadyWinUsb`) và COM port, nhưng chip XCK26 đang tắt nguồn (0V).<br>- Khi bấm **`Connect`**, `k26_probe_jtag` bắt buộc kiểm tra **phản hồi thật từ silicon XCK26**: `IDCODE` hợp lệ (khác `0x00000000` & `0xFFFFFFFF`, đúng Xilinx MID `0x049`), `uscale.axi arp_examine` thành công, và đọc `CSU_IDCODE (0xFFCA0040)` hợp lệ.<br>- Nếu FTDI mở được nhưng XCK26 không phản hồi (`all zeroes` / `all ones` / `DAP fail`) → trả mã lỗi chuyên biệt **`ERR: K26_BOARD_POWER_OFF`**: **không** gán `m_connected = true`, **không** hiển thị Boot Mode giả `0x0`, hiển thị cảnh báo rõ *"USB JTAG cable OK, but K26 board power is OFF — turn ON board power and click Connect again"*, giữ `PortComboBox` mở để người dùng bật nguồn rồi bấm `Connect` lại ngay 1 click.<br>- **Bảo vệ rút nguồn 12V sau khi đã Connect:** Vì FTDI vẫn ăn nguồn USB nên Windows không bắn `WM_DEVICECHANGE` khi tắt 12V; Step 1 lúc bấm **`Start Flash`** luôn chạy lại `k26_probe_jtag` kiểm tra `IDCODE` + `CSU_IDCODE` → phát hiện mất nguồn ngay trong `< 1 giây`, dừng sạch, xóa Boot Mode cũ về `Unknown` và báo lỗi mất nguồn board. |
| **5** | **Giữ nguyên 100% chuẩn UX & bảo mật hiện tại** | Giữ nguyên Qt Designer `.ui` + `theme.qss` (VS Code Dark+ WCAG AAA `#9CDCFE` Done / `#E2C08D` Running với dấu chấm động), `PortComboBox` tự refresh (không nút Refresh) + khóa COM khi connect JTAG, `Save Log...` chỉ xuất `.txt`, cài driver 1-click khóa cứng Interface 0 (`wdi-simple.exe --iid 0`), không lộ thuật toán/khóa mã hóa trong UI & `docs/USER_GUIDE.md`, tổng dung lượng `< 100 MB`. |

---

## 2. Kiến trúc tổng thể & Luồng trạng thái

```mermaid
flowchart TD
    A["Người dùng chọn file .flash<br/>(đọc manifest.target = qspi | emmc,<br/>CHƯA báo lỗi mismatch)"] --> B{"Người dùng bấm Connect"}
    B --> C["Kiểm tra FTDI Driver + Chạy nền k26_probe_jtag<br/>Xác thực IDCODE (0x049) + DAP + CSU_IDCODE (0xFFCA0040)"]
    C --> P{"K26 SOM có nguồn?<br/>(IDCODE & CSU_ID hợp lệ)"}
    P -- "Không (all zeroes/ones,<br/>K26_BOARD_POWER_OFF)" --> Q["KHÔNG chốt Connected & KHÔNG đọc Boot Mode<br/>Cảnh báo: Board K26 chưa cấp nguồn (12V)<br/>Giữ nút Connect sẵn sàng thử lại"]
    P -- "Có (XCK26 sống)" --> D["Khóa PortComboBox + Mở UART (nếu có)<br/>Hiển thị Boot Mode: QSPI32 (0x2) hoặc eMMC (0x6)"]
    D --> E{"Bấm Disconnect<br/>hoặc rút cáp USB?"}
    E -- "Có" --> F["Xóa sạch Boot Mode đã detect -> Unknown<br/>Mở khóa PortComboBox<br/>(Connect lại sẽ detect mới từ đầu)"]
    E -- "Không -> Bấm Start Flash" --> G{"Đã connect JTAG<br/>& đã detect Boot Mode?"}
    G -- "Khác target của .flash" --> H["CHẶN NẠP & Báo lỗi lệch Boot Mode<br/>(VD: Board=eMMC 0x6 vs File=QSPI)"]
    G -- "Khớp QSPI (0x1/0x2)" --> I["Luồng QSPI:<br/>k26_qspi_flasher.elf | Offset 0x200000<br/>Auto BP Unlock -> Program -> CRC32 -> Restore 0x2100"]
    G -- "Khớp eMMC (0x6)" --> J["Luồng eMMC:<br/>k26_emmc_flasher.elf | SD0 0xFF160000<br/>EXT_CSD[179]=0x00 -> MBR+FAT32 /BOOT.BIN<br/>Program LBA 3144 -> CRC32 -> Restore 0x6100"]
```

---

## 3. Lưu ý phần cứng bắt buộc cho nhánh eMMC (AMD UG1085 & Vitis FSBL)

1. **Zynq UltraScale+ MPSoC (XCK26) bắt buộc FAT16/FAT32 khi boot `eMMC18` (`0x6`):**
   - Theo **AMD UG1085 (Chapter 11)** và mã nguồn **`xfsbl_sd.c`**, BootROM của Zynq UltraScale+ **không hỗ trợ boot eMMC raw không có phân vùng** (tính năng raw eMMC boot chỉ có từ dòng Versal ACAP). Cả CSU BootROM lẫn Vitis FSBL (`xilffs` FatFs) đều tìm tệp **`BOOT.BIN`** tại gốc **Phân vùng 1 (FAT16/FAT32)** trên **User Data Area** của eMMC.
   - **Giải pháp gọn nhẹ (0 thư viện FatFs trên K26 target):**
     - `k26_emmc_flasher.elf` (~14 KB trong OCM) chỉ làm nhiệm vụ đọc/ghi/xóa block 512 B và tính CRC32.
     - Trên PC host, thêm lớp `Fat32BootImageBuilder` (~180 dòng C++17, không thư viện ngoài) tự bọc `BOOT.bin` thành bảng **MBR (`LBA 0`) + Phân vùng 1 FAT32 (`260 MB`, cluster `4 KB`, `66,424` clusters chuẩn Microsoft FAT32) + `/BOOT.BIN` lưu liên tục từ `LBA 3144` (Cluster 3)**.
     - Metadata chỉ tốn **`~550 KB`** (**< 0.5 giây** truyền JTAG), hỗ trợ `BOOT.bin` tới **`250 MB`** (vượt xa giới hạn 4 MB của Boot Partition 1), tự đưa `EXT_CSD[179]` về `0x00` (User Data Area), và kiểm tra **IEEE CRC32** chính xác 100% cả metadata lẫn `BOOT.BIN`.
2. **Yêu cầu `fsbl.elf` đầu vào:**
   - Gói `.flash` cho `target=qspi`: `fsbl.elf` bật GQSPI + DDR4.
   - Gói `.flash` cho `target=emmc`: `fsbl.elf` bật **SD0 (MIO 13–22, 8-bit eMMC 1.8V)** + DDR4.
3. **3 quy tắc phần cứng đã kiểm chứng thực tế trên KV260 (BẮT BUỘC giữ vững cho nhánh eMMC):**
   - **Cờ biên dịch `-mstrict-align` (ARMv8 khi tắt MMU):** Mọi file C bare-metal của `k26_emmc_flasher.elf` (`sdhci.c`, `emmc.c`, `main_emmc.c`, `crc32.c`) **bắt buộc** biên dịch với `-mstrict-align` (vì `start.S` tắt MMU nên mọi vùng RAM mặc định là `Device-nGnRnE`, lệnh unaligned load/store sẽ gây Alignment Fault treo Cortex-A53).
   - **Quy tắc JimTcl `catch { ... }` trong `openocd/scripts/k26_procs.tcl`:** **Tuyệt đối không** đặt `return ...` bên trong khối `if {[catch { ... } err]}` (kể cả khi viết `k26_restore_emmc_boot` và nâng cấp `k26_probe_jtag`) — trong JimTcl của OpenOCD, `return` nằm trong `catch` trả về mã `2` (`TCL_RETURN` ≠ `0`) làm nhánh `if` luôn tưởng bị lỗi; luôn lưu `set out ...` trong `catch` rồi `return $out` / `return "OK"` **sau** dấu `}` đóng khối `if`.
   - **Layout FT4232H KV260 (`interface_kv260_ft4232h.cfg`):** Giữ `ftdi layout_init 0x0008 0x002b` (kéo `ADBUS5` xuống mức thấp làm chân OE mở bộ đệm JTAG).

---

## 4. Kế hoạch thay đổi từng bước theo module

### Bước 1 — Bổ sung Bare-Metal AArch64 eMMC Flasher (`target_flasher/`)
Giữ nguyên hoàn toàn `k26_qspi_flasher.elf` (`~10.7 KB`, **không sửa luồng QSPI đang ổn định!**) và bổ sung bản build song song **`target_flasher/bin/k26_emmc_flasher.elf` (`~14 KB`)**:
1. **`[NEW]` `target_flasher/src/mailbox_emmc.h`:**
   - Giữ chung địa chỉ OCM/DDR (`0xFFFE0000` Mailbox, `0x02000000` DDR 512 KB chunk, `0xFFFE1000` OCM 64 KB fallback).
   - Magic riêng `0x4B323645U` (`"K26E"`), version `2`, dùng địa chỉ **LBA 512-byte** (`start_lba`, `sector_count` hỗ trợ tới 2 TB cho eMMC 16 GB), trả về `emmc_cid_info` (`MID` + `PNM`) và `emmc_ext_info` (`part_cfg_before`, `bus_width`, `clk_mhz`).
2. **`[NEW]` `target_flasher/src/sdhci.h` & `sdhci.c`:**
   - Driver Arasan SDHCI 3.0 tại **`SD0 = 0xFF160000`** (có hook `K26_HOST_TEST` để unit test 100% trên host): `SW_RST_ALL`, nguồn bus **1.8V** (`PWR_CTRL 0x29 = 0x0B`), đọc base clock từ `CAPS_LO (0x40)`, clock `400 kHz` nhận diện → `25–26 MHz` SDR 8-bit (`HOST_CTRL1 0x28 |= 0x20`), truyền PIO 32-bit qua `BUF_DATA (0x20)` đa block tới 128 block/lần kèm `AUTO_CMD12`.
3. **`[NEW]` `target_flasher/src/emmc.h` & `emmc.c`:**
   - Khởi tạo JEDEC eMMC 5.1: `CMD0` → `CMD1 (0x40FF8080)` → `CMD2` (CID) → `CMD3` (RCA=1) → `CMD9` (CSD) → `CMD7` → `CMD8` (`EXT_CSD`).
   - Tự kiểm tra `EXT_CSD[179]` (`PARTITION_CONFIG`): nếu `(part_cfg & 0x3F) != 0x00`, gửi `CMD6 (0x03B30000)` đưa về **User Data Area (`0x00`)** và kiểm chứng lại; kiểm tra `USER_WP` báo `K26_ERR_EMMC_WP` nếu khóa cứng.
   - Đổi bus 8-bit (`CMD6 0x03B70200`), hỗ trợ `emmc_write_blocks` (`CMD25`), `emmc_read_blocks` (`CMD18`), `emmc_erase_range` (`CMD35/36/38` + xóa trắng `0x00` header MBR/VBR tại `LBA 0` và `LBA 2048`).
4. **`[NEW]` `target_flasher/src/main_emmc.c`** + **`[MODIFY]` [`target_flasher/Makefile`](../target_flasher/Makefile)**, **[`scripts/build_flasher.ps1`](../scripts/build_flasher.ps1)**, **[`.gitignore`](../.gitignore)**, **[`src/resources/resources.qrc`](../src/resources/resources.qrc)**:
   - Biên dịch cả `target_flasher/bin/k26_qspi_flasher.elf` và `target_flasher/bin/k26_emmc_flasher.elf` và nhúng cả hai vào `resources.qrc` (chỉ tăng ~14 KB).

---

### Bước 2 — OpenOCD Scripts (`openocd/scripts/`)
- **`[MODIFY]` [`openocd/scripts/k26_procs.tcl`](../openocd/scripts/k26_procs.tcl):**
  - Nâng cấp **`k26_probe_jtag`** với lớp bảo vệ **Board Power OFF** (khi FTDI ăn nguồn USB nhưng K26 chưa cấp nguồn):
    - Kiểm tra `tap_id` / `idcode`: từ chối ngay nếu `0x00000000`, `0xFFFFFFFF`, hoặc manufacturer ID (`(idcode >> 1) & 0x7FF`) khác Xilinx (`0x049`).
    - Kiểm tra `uscale.axi arp_examine` và `csu_id` (`0xFFCA0040`) khác `0x00000000` & `0xFFFFFFFF` (chứng minh miền nguồn PS/LPD thực sự đang chạy).
    - Nếu lỗi scan chain / all-zeroes / all-ones / DAP examine fail → trả chuẩn `ERR: K26_BOARD_POWER_OFF: ...` để tầng C++/UI tách bạch rõ với lỗi thiếu driver FTDI.
  - Giữ nguyên `k26_restore_qspi_boot` (`0x2100`).
  - Thêm proc **`k26_restore_emmc_boot`**: xóa `CSU_MULTI_BOOT (0xFFCA0010) = 0x0`, ghi `CRL_APB.BOOT_MODE_USER (0xFF5E0200) = 0x00006100` (`eMMC18 / SD0`), kích `RESET_CTRL |= 0x10`.

---

### Bước 3 — Host Core Engine (`src/core/`)
1. **`[NEW]` `src/core/Fat32BootImageBuilder.h` & `.cpp`:**
   - Xây dựng ảnh MBR (`LBA 0`) + FAT32 `260 MB` (`LBA 2048..3143`) + dải `BOOT.BIN` liên tục từ `LBA 3144` cùng CRC32 kỳ vọng cho từng phân đoạn.
2. **`[MODIFY]` [`src/core/FirmwareValidator.h`](../src/core/FirmwareValidator.h) & `.cpp`:**
   - Tách ngưỡng dung lượng theo target: `kMaxQspiSizeBytes = 64 MB` (offset `0x200000` → max `62 MB`), `kMaxEmmcBootBinSizeBytes = 250 MB`.
3. **`[MODIFY]` [`src/core/FlashPackage.h`](../src/core/FlashPackage.h) & `.cpp`:**
   - Thêm `enum class FlashTargetMedia { Qspi = 0, Emmc = 1 };` và trường `FlashTargetMedia targetMedia` trong `FlashPackageInfo` & `FlashPackageSession`.
   - Đọc `"target"` từ `manifest.json` (`"emmc"` → `Emmc`; `"qspi"` hoặc rỗng cho gói cũ → `Qspi`).
   - Tăng `kMaxPackageBytes` lên `256 MB`; validate kích thước `BOOT.bin` khớp với `targetMedia` của gói.
4. **`[MODIFY]` [`src/core/FlashController.h`](../src/core/FlashController.h) & `.cpp`:**
   - Thêm helper `static DetectedBootMode parseBootModePor(uint32_t bootPorReg)` (`Qspi`, `Emmc`, `Unsupported`, `Unknown`) và phân loại lỗi **`K26_BOARD_POWER_OFF`** trong `formatFriendlyErrorHint()` (tách bạch rõ *"IC JTAG USB OK nhưng board K26 chưa cấp nguồn 12V"* với *"thiếu driver JTAG"*).
   - Mở rộng tín hiệu `jtagTestFinished(bool success, bool boardPowerOff, QString idcodeHex, uint32_t bootPorReg, QString detail)` (hoặc slot riêng `probeBootModeOnConnect`) để `MainWindow` chạy nền lúc nhấn `Connect` mà không chặn UI và nhận đầy đủ trạng thái nguồn + `bootPorReg`.
   - Trong `startFlashing(const FlashJobConfig &job)`:
     - Sau Step 1 (`Connect JTAG`), chạy `k26_probe_jtag` xác thực lại nguồn XCK26 (`IDCODE` + `CSU_IDCODE`) và đọc `boot_por` thực tế từ phần cứng.
     - Nếu phát hiện `K26_BOARD_POWER_OFF`: dừng ngay ở Step 1 trong `< 1 giây`, báo mất nguồn board và yêu cầu UI reset trạng thái kết nối + Boot Mode về `Unknown`.
     - Nếu `boot_por` là mode không hỗ trợ hoặc **khác** với `job.packageTarget` (`QSPI` vs `eMMC`): dừng ngay Step 1 với lỗi rõ ràng (không xóa/ghi bất kỳ byte nào!).
     - Nếu khớp `QSPI`: chạy nguyên luồng QSPI hiện tại (`k26_qspi_flasher.elf`, offset `0x200000`, `k26_restore_qspi_boot`).
     - Nếu khớp `eMMC`: chạy luồng eMMC (`k26_emmc_flasher.elf`, `Fat32BootImageBuilder`, `EXT_CSD[179]=0x00`, `LBA 0` + `LBA 2048..3143` + `BOOT.BIN` tại `LBA 3144`, verify CRC32, `k26_restore_emmc_boot`).

---

### Bước 4 — Giao diện Qt Designer (`.ui`), Trạng thái Connect/Mismatch & Scripts
1. **`[MODIFY]` [`src/ui/MainWindow.h`](../src/ui/MainWindow.h), [`MainWindow.cpp`](../src/ui/MainWindow.cpp), [`MainWindow.ui`](../src/ui/MainWindow.ui), [`StepChecklistWidget.h/.cpp`](../src/ui/StepChecklistWidget.cpp):**
   - **Tự detect Boot Mode & kiểm tra nguồn K26 khi nhấn `Connect`:**
     - Thêm state `bool m_bootModeDetected = false; bool m_probingConnect = false; uint32_t m_detectedBootPor = 0; DetectedBootMode m_detectedBootMode = Unknown;`.
     - Khi nhấn **`Connect`** và FTDI driver sẵn sàng: hiển thị ngắn gọn `"Probing K26 JTAG & Boot Mode..."` rồi gọi worker chạy `k26_probe_jtag` (không bật popup `QMessageBox` như nút `Test JTAG`).
     - **Nếu XCK26 phản hồi hợp lệ (Board có nguồn):** chốt `m_connected = true`, mở UART (nếu có COM), khóa `PortComboBox`, đổi nút sang `Disconnect`, cập nhật badge kết nối & dòng `Target:` hiển thị rõ Boot Mode (`Connected (COM5) — JTAG Ready | Boot Mode: QSPI32 (0x2)` hoặc `Boot Mode: eMMC (0x6)`), đồng thời cập nhật nhãn Step 4–8 trong `StepChecklistWidget` tương ứng (`QSPI` hay `eMMC`).
     - **Nếu XCK26 không phản hồi (`K26_BOARD_POWER_OFF`):** giữ `m_connected = false`, `m_bootModeDetected = false`, giữ `PortComboBox` mở và nút vẫn là `Connect`, hiển thị badge cảnh báo `USB JTAG OK — Board Power OFF` + banner nhắc bật nguồn 12V cho board rồi bấm `Connect` lại.
   - **Reset trạng thái khi ngắt kết nối (chống bug tráo board):**
     - Khi nhấn **`Disconnect`** hoặc khi `onUsbDeviceChanged()` phát hiện rút cáp USB / mất JTAG: đặt lại ngay `m_bootModeDetected = false; m_detectedBootMode = Unknown; m_detectedBootPor = 0;`.
     - Lần bấm **`Connect`** tiếp theo luôn thực hiện probe mới hoàn toàn từ phần cứng.
   - **Kiểm tra lệch `target` đúng thời điểm theo yêu cầu:**
     - **Không** báo lỗi lúc `loadFlashPackage()` hay lúc `onConnectBootModeDetected()`.
     - Khi người dùng bấm **`Start Flash`** *(hoặc `Verify Flash Only` / `Erase...`)*:
       - Nếu `m_connected && m_bootModeDetected` và `m_detectedBootMode != m_flashPkg.targetMedia` (hoặc `m_detectedBootMode == Unsupported`): **chặn ngay**, hiển thị banner đỏ + `QMessageBox::warning` báo rõ Boot Mode phần cứng đang detect khác với target của file `.flash` và yêu cầu chọn đúng file `.flash`.
       - Nếu chưa connect mà bấm thẳng `Start Flash`: chuyển xuống `FlashController` Step 1 tự connect JTAG + đọc `0xFF5E0204` và cũng chặn với cùng thông báo lỗi nếu lệch target.
   - **Hộp thoại `Tools → Erase...` thích ứng theo mode:**
     - Mode QSPI: xóa từ offset `0x200000` (`16 MB` / `32 MB` / phần còn lại).
     - Mode eMMC: xóa User Data Area (`First 64 MB` / `First 256 MB` / `Full User Area CMD38`).
   - **`Help → About`:** Hiển thị thông số cơ bản của cả hai bộ nhớ K26 SOM hỗ trợ (`512 Mb QSPI NOR Flash` và `16 GB Onboard eMMC SD0`) — **tuyệt đối không nhắc mã hóa/khóa**.
2. **`[MODIFY]` [`scripts/pack_flash.ps1`](../scripts/pack_flash.ps1) & `scripts/pack_flash.bat`:**
   - Thêm tham số `[ValidateSet("qspi","emmc")] [string]$Target = "qspi"` ghi vào `manifest.json` (`"target": $Target`).
   - Có thể thêm `scripts/pack_flash_emmc.bat` kéo-thả nhanh cho gói eMMC (không đóng gói vào installer).
3. **`[MODIFY]` [`docs/USER_GUIDE.md`](../docs/USER_GUIDE.md), [`docs/DEV_QT6_AND_PACKAGING_GUIDE.md`](../docs/DEV_QT6_AND_PACKAGING_GUIDE.md), [`README.md`](../README.md), [`AGENTS.md`](../AGENTS.md):**
   - Cập nhật đầy đủ luồng Auto-Detect Boot Mode khi bấm `Connect`, cơ chế kiểm tra khớp target khi bấm `Start Flash`, và hướng dẫn đóng gói `-Target qspi` / `-Target emmc`.

---

## 5. Kế hoạch kiểm chứng (Verification Plan)

### Automated Tests (6/6 CTest Suites — 100% PASS)
1. **`TargetFlasherCTest` (`tests/test_target_flasher_c.cpp`):** Giữ 100% test QSPI cũ + bổ sung toàn bộ test cho `sdhci.c` & `emmc.c` (`K26_HOST_TEST=1`: `CMD0..CMD8`, `SEC_COUNT` 16 GB, tự xóa `EXT_CSD[179]` từ `0x48` → `0x00`, `K26_ERR_EMMC_WP`, ghi/đọc `CMD25`/`CMD18`, xóa `CMD35/36/38`, CRC32).
2. **`FirmwareValidatorTest` (`tests/test_firmware_validator.cpp`):** Kiểm chứng `Fat32BootImageBuilder` (MBR `0x55AA`, phân vùng `0x0C` tại LBA `2048`, `>= 65,525` clusters, `FAT1 == FAT2`, `BOOT    BIN` liên tục từ Cluster 3, CRC32 payload khớp 100%) + ngưỡng size QSPI & eMMC.
3. **`OpenOcdClientTest` (`tests/test_openocd_client.cpp`):** Framing `\x1a`, abort tức thì.
4. **`FlashControllerTest` (`tests/test_flash_controller.cpp`):**
   - Giữ 100% test luồng QSPI (offset `0x200000`, preserve `0x0..0x1FFFFF`, 2x retry, Verify-Only, Erase-Only).
   - Bổ sung test luồng eMMC đầy đủ (FullFlash với MBR+FAT32+`BOOT.BIN` tại `LBA 3144`, 2x retry, Verify-Only, Erase-Only `CMD38`, `k26_restore_emmc_boot`).
   - Test **chặn mismatch**: board `eMMC (0x6)` + gói `target=qspi` → FAIL ngay ở Step 1; board `QSPI32 (0x2)` + gói `target=emmc` → FAIL ngay ở Step 1.
   - Test **bảo vệ `K26_BOARD_POWER_OFF`**: OpenOCD trả `ERR: K26_BOARD_POWER_OFF` hoặc `idcode=0x00000000` / `0xFFFFFFFF` → dừng sạch ở Step 1 không đụng vào Flash/eMMC và trả đúng gợi ý bật nguồn 12V.
5. **`UiComponentsTest` (`tests/test_ui_components.cpp`):**
   - Test bấm `Connect` tự chạy detect Boot Mode và hiển thị lên badge (`QSPI32 (0x2)` / `eMMC (0x6)`).
   - Test **Board Power OFF (`K26_BOARD_POWER_OFF`)**: FTDI driver `ReadyWinUsb` nhưng XCK26 không phản hồi (`idcode=0x0` / `0xFFFFFFFF` / DAP fail) → `m_connected` vẫn `false`, không hiện Boot Mode giả, `PortComboBox` không bị kẹt khóa, badge & banner cảnh báo rõ board chưa cấp nguồn; và nếu tắt nguồn 12V sau khi đã connect rồi bấm `Start Flash`, Step 1 chặn ngay & reset Boot Mode về `Unknown`.
   - Test bấm `Disconnect` → xóa sạch Boot Mode cũ → cắm board khác & bấm `Connect` lại → detect lại ra Boot Mode mới (không dính cache board cũ!).
   - Test chọn file `.flash` khác target **chưa** báo lỗi; bấm `Start Flash` khi đã connect JTAG + đã detect Boot Mode khác target → **chặn & báo lỗi đúng thời điểm**!
   - Chụp ảnh trực quan trên Windows 11 (`QT_QPA_PLATFORM=windows`) cho cả 2 mode QSPI & eMMC + màn hình báo lỗi mismatch.
6. **`FlashPackageTest` (`tests/test_flash_package.cpp`):** Kiểm chứng `pack_flash.ps1 -Target qspi` và `-Target emmc`, tương thích ngược gói QSPI cũ không có trường `target`, và xóa sạch file tạm.

### Lệnh Build, Test & Đóng gói khi quay lại thực thi
```powershell
# 1. Build cả 2 bare-metal ELF: k26_qspi_flasher.elf & k26_emmc_flasher.elf
powershell -ExecutionPolicy Bypass -File scripts\build_flasher.ps1

# 2. Build Release (0 warnings -Wall -Wextra) & chạy 6/6 CTest suites
powershell -ExecutionPolicy Bypass -File scripts\build_app.ps1 -Clean

# 3. Đóng gói lại bộ cài đơn dist\K26Flasher-Setup-1.0.0.exe (< 100 MB)
powershell -ExecutionPolicy Bypass -File scripts\package_installer.ps1
```

### Kiểm chứng thực tế trên phần cứng
1. **Kiểm tra bảo vệ chưa cấp nguồn (trên KV260 chỉ cắm USB, rút nguồn 12V):** bấm `Connect` → app báo rõ `USB JTAG OK — Board Power OFF`, không hiện Boot Mode giả `0x0`, không kẹt `Disconnect`; cắm nguồn 12V → bấm `Connect` lại → detect ngay `Boot Mode: QSPI32 (0x2)`. Thử rút nguồn 12V sau khi đã `Connect` rồi bấm `Start Flash` → bị chặn ngay ở Step 1 trong `< 1 giây` và xóa Boot Mode cũ.
2. **Kiểm tra trên mạch QSPI (KV260 / custom QSPI):** bấm `Connect` → hiện `Boot Mode: QSPI32 (0x2)` → nạp gói `.flash (target=qspi)` PASS; thử chọn gói `target=emmc` và bấm `Start Flash` → bị chặn ngay.
3. **Kiểm tra đổi mạch sang Production K26 eMMC (`MODE=0x6`):** bấm `Disconnect` → đổi sang mạch custom eMMC → bấm `Connect` → tự detect lại thành `Boot Mode: eMMC (0x6)` → thử chọn gói `target=qspi` bấm `Start Flash` → bị chặn ngay; chọn gói `target=emmc` bấm `Start Flash` → PASS → rút nguồn cắm lại board tự cold-boot đúng chương trình qua UART Console.
