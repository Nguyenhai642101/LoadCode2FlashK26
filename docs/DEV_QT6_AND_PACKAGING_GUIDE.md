# Hướng dẫn Tạo / Mở Project trên Qt 6 & Đóng gói `BOOT.bin` + `fsbl.elf` thành 1 file `.flash`

> **Tài liệu nội bộ R&D — KHÔNG phân phối ra xưởng / khách hàng.**  
> Script đóng gói (`scripts/package_installer.ps1`) chỉ chép duy nhất `docs/USER_GUIDE.md` vào bộ cài `K26Flasher-Setup-1.0.0.exe`; tài liệu này và các script `pack_flash*` / `unpack_flash*` hoàn toàn không được đóng gói vào file cài đặt phân phối.

---

## Mục lục

1. [Phần 1: Hướng dẫn tạo, mở và biên dịch Project trên Qt 6](#phần-1-hướng-dẫn-tạo-mở-và-biên-dịch-project-trên-qt-6)
   - [1.1. Yêu cầu phiên bản & thành phần Qt 6](#11-yêu-cầu-phiên-bản--thành-phần-qt-6)
   - [1.2. Cách 1 — Cài toolchain tự động & build bằng script (Khuyên dùng)](#12-cách-1--cài-toolchain-tự-động--build-bằng-script-khuyên-dùng)
   - [1.3. Cách 2 — Mở và phát triển trực tiếp trên Qt Creator (Qt 6 IDE)](#13-cách-2--mở-và-phát-triển-trực-tiếp-trên-qt-creator-qt-6-ide)
   - [1.4. Cách 3 — Tạo mới một Qt 6 Widgets CMake Project từ đầu theo chuẩn dự án](#14-cách-3--tạo-mới-một-qt-6-widgets-cmake-project-từ-đầu-theo-chuẩn-dự-án)
   - [1.5. Chạy Automated Tests & đóng gói lại Installer `< 100 MB`](#15-chạy-automated-tests--đóng-gói-lại-installer--100-mb)
2. [Phần 2: Hướng dẫn đóng gói `BOOT.bin` + `fsbl.elf` thành 1 file `.flash` duy nhất](#phần-2-hướng-dẫn-đóng-gói-bootbin--fsblelf-thành-1-file-flash-duy-nhất)
   - [2.1. Chuẩn bị thư mục đầu vào (`BOOT.bin` và `fsbl.elf`)](#21-chuẩn-bị-thư-mục-đầu-vào-bootbin-và-fsblelf)
   - [2.2. Cách 1 — Đóng gói nhanh bằng kéo-thả (`pack_flash.bat`)](#22-cách-1--đóng-gói-nhanh-bằng-kéo-thả-pack_flashbat)
   - [2.3. Cách 2 — Đóng gói bằng PowerShell (`pack_flash.ps1`, gắn Version & kiểm soát đầu ra)](#23-cách-2--đóng-gói-bằng-powershell-pack_flashps1-gắn-version--kiểm-soát-đầu-ra)
   - [2.4. Mở gói kiểm tra chéo & xác thực trên app (`unpack_flash.ps1`)](#24-mở-gói-kiểm-tra-chéo--xác-thực-trên-app-unpack_flashps1)
   - [2.5. Cấu trúc kỹ thuật file `.flash` & vòng đời bảo mật](#25-cấu-trúc-kỹ-thuật-file-flash--vòng-đời-bảo-mật)
3. [Phần 3: Xử lý lỗi thường gặp](#phần-3-xử-lý-lỗi-thường-gặp)

---

## Phần 1: Hướng dẫn tạo, mở và biên dịch Project trên Qt 6

### 1.1. Yêu cầu phiên bản & thành phần Qt 6

Dự án **K26 SOM QSPI Flasher** viết bằng **C++17 + Qt 6 Widgets** trên Windows 10/11 (x64) với hệ thống build **CMake + Ninja**. Để tránh lỗi lệch ABI và đảm bảo dung lượng bản phát hành `< 100 MB`, cần dùng đúng bộ thành phần sau:

| Thành phần | Phiên bản khuyến nghị | Ghi chú bắt buộc |
|---|---|---|
| **Qt 6** | **Qt 6.8.3** (`win64_mingw`) | Bắt buộc có các module: `Core`, `Gui`, `Widgets`, `Network`, **`SerialPort`** (`qtserialport`), và `Test` (để chạy CTest) |
| **Compiler** | **MinGW 13.1.0 64-bit** (`mingw1310_64`) | **Bắt buộc khớp ABI Qt 6.8.x** (không dùng MinGW 11.2 / 8.1 cũ) |
| **Build system** | **CMake >= 3.21** + **Ninja** | Dự án dùng `CMakeLists.txt` (không dùng `.pro` / qmake) |
| **Thư viện Windows** | `setupapi`, `shell32`, `bcrypt` | Có sẵn trong MinGW & Windows 10/11 — **không cài thêm OpenSSL / libarchive** |
| **IDE (tùy chọn)** | **Qt Creator 14+** hoặc VS Code | Không bắt buộc nếu build qua CLI bằng `scripts\build_app.ps1` |

---

### 1.2. Cách 1 — Cài toolchain tự động & build bằng script (Khuyên dùng)

Nếu máy tính chưa cài Qt 6, bạn **không cần tải Qt Online Installer thủ công**. Repo đã tích hợp sẵn bộ script tải toàn bộ toolchain portable vào thư mục `.tools\` (nằm trong `.gitignore`, không đẩy lên Git):

```powershell
# 1. Clone source code từ GitHub Private repo
git clone https://github.com/Nguyenhai642101/LoadCode2FlashK26.git
cd LoadCode2FlashK26

# 2. Chạy 1 lần duy nhất: tải Qt 6.8.3 + qtserialport + MinGW 13.1 + CMake + Ninja
#    + AArch64 GCC + OpenOCD + libwdi + Zadig + Inno Setup vào .tools\
powershell -ExecutionPolicy Bypass -File scripts\setup_devtools.ps1

# 3. Biên dịch công cụ cài driver 1-click khóa cứng Interface 0 -> .tools\wdi-simple\wdi-simple.exe
powershell -ExecutionPolicy Bypass -File scripts\build_wdi_simple.ps1

# 4. Biên dịch K26Flasher.exe (Release) và tự chạy toàn bộ 6 bộ test CTest
powershell -ExecutionPolicy Bypass -File scripts\build_app.ps1 -Clean
```

Kết quả build nằm tại `build\K26Flasher.exe`.

---

### 1.3. Cách 2 — Mở và phát triển trực tiếp trên Qt Creator (Qt 6 IDE)

Bạn có thể mở project này trong **Qt Creator** theo 1 trong 2 phương án cấu hình Kit:

#### Phương án A: Dùng Qt 6 đã cài qua Qt Online Installer / Maintenance Tool
1. Mở **Qt Maintenance Tool** → **Add or remove components**.
2. Chọn đúng các mục sau rồi cài đặt:
   - `Qt` → `Qt 6.8.3` → **`MinGW 13.1.0 64-bit`**
   - `Qt` → `Qt 6.8.3` → `Additional Libraries` → **`Qt Serial Port`** *(bắt buộc — nếu thiếu, CMake sẽ báo không tìm thấy `Qt6SerialPort`)*
   - `Build Tools` → **`MinGW 13.1.0 64-bit`**, **`CMake`**, **`Ninja`**
   - `Qt Creator`

#### Phương án B: Trỏ Qt Creator dùng lại bộ Qt trong `.tools\` (không tốn dung lượng cài 2 lần)
Nếu bạn đã chạy `scripts\setup_devtools.ps1`, mở **Edit → Preferences → Kits** trong Qt Creator và khai báo thủ công 1 Kit:
- **Qt Version:** trỏ tới `.tools\qt\6.8.3\mingw_64\bin\qmake.exe`
- **C Compiler:** `.tools\qt\Tools\mingw1310_64\bin\gcc.exe`
- **C++ Compiler:** `.tools\qt\Tools\mingw1310_64\bin\g++.exe`
- **CMake:** `.tools\qt\Tools\CMake_64\bin\cmake.exe`
- **Ninja:** `.tools\qt\Tools\Ninja\ninja.exe`

#### Các bước mở, cấu hình và chạy project trong Qt Creator
1. Chọn **File → Open File or Project...** và chọn file **`CMakeLists.txt`** ở thư mục gốc repo.
2. Tại màn hình **Configure Project**, tick chọn Kit **Desktop Qt 6.8.3 MinGW 64-bit** (khuyên dùng cấu hình **Release** hoặc **RelWithDebInfo**), sau đó bấm **Configure Project**.
3. Trong mục **Projects → Build & Run → Build Steps**, đảm bảo `CMAKE_BUILD_TYPE` là `Release` (hoặc `Debug` khi cần đặt breakpoint).
4. Bấm **Build (`Ctrl + B`)** để biên dịch 3 target chính:
   - `k26flasher_core` (thư viện tĩnh chứa lõi validate, `.flash`, OpenOCD client, state machine nạp, driver helper, logger)
   - `k26flasher_ui` (thư viện tĩnh chứa giao diện Qt Designer `MainWindow.ui`, `UartMonitorWidget.ui`, `DriverSetupDialog.ui`, các custom widget `PortComboBox`, `StepChecklistWidget`, và theme `src/resources/theme.qss` qua `ui_theme.qrc`)
   - `K26Flasher` (file chạy GUI `K26Flasher.exe` có nhúng sẵn cả **`target_flasher/bin/k26_qspi_flasher.elf`** lẫn **`target_flasher/bin/k26_emmc_flasher.elf`** và `app.ico` qua `src/resources/resources.qrc`)
5. **Chỉnh sửa giao diện trực quan bằng Qt Designer (kéo-thả trong Qt Creator):**
   - Double-click trực tiếp vào các file form `.ui` trong cây project của Qt Creator để kéo-thả layout, đổi kích thước (`minimumSize`, `margin`, `spacing`), đổi chữ hiển thị mà **không cần sửa code C++**:
     - `src/ui/MainWindow.ui` — Cửa sổ chính (Menu bar, thanh kết nối `Port (COM / JTAG)`, khung `.flash`, tiến trình nạp, tab `UART Console` / `Flash Log`)
     - `src/ui/UartMonitorWidget.ui` — Khung terminal UART Console (thanh trạng thái, console, ô nhập lệnh TX, nút `Save Log...` xuất `.txt`)
     - `src/ui/DriverSetupDialog.ui` — Hộp thoại cài driver JTAG Interface 0 (1-click & Zadig)
   - Các widget tùy biến được nhúng sẵn vào `MainWindow.ui` bằng cơ chế **Promoted Widget** chuẩn của Qt Designer:
     | Class trong `.ui` | Lớp gốc Qt | Header | Vai trò |
     |---|---|---|---|
     | `PortComboBox` | `QComboBox` | `ui/PortComboBox.h` | Dropdown tự động refresh danh sách cổng COM/JTAG khi mở ở trạng thái chưa kết nối (không cần nút Refresh) và tự khóa khi đã kết nối JTAG |
     | `StepChecklistWidget` | `QWidget` | `ui/StepChecklistWidget.h` | Checklist 8 bước nạp có dấu chấm động (`QTimer`) và màu trạng thái VS Code Dark+ |
     | `UartMonitorWidget` | `QWidget` | `ui/UartMonitorWidget.h` | Tab UART Console tích hợp (chỉnh layout trong `UartMonitorWidget.ui`) |
   - **Đổi màu sắc, font chữ, bo góc, padding:** Mở duy nhất file **`src/resources/theme.qss`** (nhúng qua `src/resources/ui_theme.qrc` và nạp bởi `src/ui/ThemeLoader.h`).
   - **Lưu ý quan trọng khi sửa `.ui`:** Giữ nguyên thuộc tính `objectName` của các nút/ô nhập (ví dụ `portCombo`, `connectBtn`, `startBtn`, `abortBtn`, `resultBanner`, `flashLog`) vì logic C++ kết nối signal/slot theo tên đó (`ui->startBtn`, ...).
6. **Lưu ý khi bấm Run (`Ctrl + R`) ngay từ Qt Creator:**
   - Để dùng được các tính năng gọi OpenOCD (`Test JTAG`, `Start Flash`) và cài driver (`Install JTAG Driver`), cần chạy sẵn `scripts\setup_devtools.ps1` và `scripts\build_wdi_simple.ps1` ít nhất 1 lần. Lớp `AppPaths` trong `src/core/FtdiProfile.cpp` tự động tìm `.tools\openocd` và `.tools\wdi-simple` khi chạy từ thư mục `build\`.
   - Nếu sửa mã nguồn bare-metal trong `target_flasher/src/*`, hãy chạy trước `powershell -ExecutionPolicy Bypass -File scripts\build_flasher.ps1` để cập nhật cả `target_flasher\bin\k26_qspi_flasher.elf` và `target_flasher\bin\k26_emmc_flasher.elf` (bắt buộc cờ `-mstrict-align`), rồi Build lại trong Qt Creator để `AUTOMOC/AUTOUIC/AUTORCC` nhúng bản ELF mới vào `K26Flasher.exe`.

---

### 1.4. Cách 3 — Tạo mới một Qt 6 Widgets CMake Project từ đầu theo chuẩn dự án

Trong trường hợp thành viên mới muốn tạo 1 project Qt 6 mới hoàn toàn trong Qt Creator theo đúng kiến trúc chuẩn của dự án này:

1. Mở Qt Creator → **File → New Project...** → **Application (Qt)** → **Qt Widgets Application** → **Choose...**.
2. **Project Location:** Đặt tên project (ví dụ `K26Flasher`) và chọn đường dẫn không chứa dấu tiếng Việt / khoảng trắng.
3. **Build System:** Chọn **`CMake`** (không chọn `qmake` hay `Qbs`).
4. **Class Information:** Tạo lớp cửa sổ chính kế thừa `QMainWindow` và **tick chọn *Generate form* (`.ui`)** để chỉnh sửa bố cục kéo-thả trực quan bằng Qt Designer.
5. **Kit Selection:** Chọn **`Desktop Qt 6.8.x MinGW 64-bit`**.
6. **Cấu hình `CMakeLists.txt` theo chuẩn dự án:**
   - Bật chuẩn C++17, `CMAKE_AUTOMOC ON`, **`CMAKE_AUTOUIC ON`** (tự biên dịch các file `.ui` bằng `uic.exe`), và `CMAKE_AUTORCC ON`.
   - Khai báo đúng các module Qt 6 cần thiết (tránh kéo thừa module nặng làm vượt ngân sách `< 100 MB`):
     ```cmake
     cmake_minimum_required(VERSION 3.21)
     project(K26Flasher VERSION 1.0.0 LANGUAGES C CXX)

     set(CMAKE_C_STANDARD 11)
     set(CMAKE_CXX_STANDARD 17)
     set(CMAKE_CXX_STANDARD_REQUIRED ON)
     set(CMAKE_AUTOMOC ON)
     set(CMAKE_AUTOUIC ON)
     set(CMAKE_AUTORCC ON)

     find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network SerialPort)
     find_package(Qt6 QUIET COMPONENTS Test)
     ```
   - Tách mã nguồn thành thư viện tĩnh `core` + `ui` (liệt kê các file `.ui` và `src/resources/ui_theme.qrc` vào `k26flasher_ui`), link vào executable `WIN32` (không bật cửa sổ console đen khi chạy GUI) và link các thư viện Win32 gốc:
     ```cmake
     if (WIN32)
         target_link_libraries(k26flasher_core PUBLIC setupapi shell32 bcrypt)
     endif()

     add_library(k26flasher_ui STATIC
         src/ui/PortComboBox.h
         src/ui/ThemeLoader.h
         src/ui/StepChecklistWidget.h
         src/ui/StepChecklistWidget.cpp
         src/ui/UartMonitorWidget.h
         src/ui/UartMonitorWidget.cpp
         src/ui/UartMonitorWidget.ui
         src/ui/DriverSetupDialog.h
         src/ui/DriverSetupDialog.cpp
         src/ui/DriverSetupDialog.ui
         src/ui/MainWindow.h
         src/ui/MainWindow.cpp
         src/ui/MainWindow.ui
         src/resources/ui_theme.qrc
     )

     add_executable(K26Flasher WIN32 src/main.cpp src/resources/resources.qrc src/resources/app.rc)
     target_link_libraries(K26Flasher PRIVATE k26flasher_ui)

     if (MINGW)
         target_compile_options(K26Flasher PRIVATE -Wall -Wextra)
         target_link_options(K26Flasher PRIVATE $<$<CONFIG:Release>:-s>)
     endif()
     ```
   - Khai báo `src/resources/ui_theme.qrc` (chứa `theme.qss`, khởi tạo qua `Q_INIT_RESOURCE(ui_theme)` trong `ThemeLoader.h` khi link thư viện tĩnh) và `src/resources/resources.qrc` để nhúng trực tiếp icon và `target_flasher/bin/k26_qspi_flasher.elf` vào trong `K26Flasher.exe`.
   - Bật `enable_testing()` và `add_subdirectory(tests)` để viết các test case `Qt6::Test` chạy qua `ctest`.

---

### 1.5. Chạy Automated Tests & đóng gói lại Installer `< 100 MB`

Sau khi chỉnh sửa code (trong Qt Creator hoặc VS Code), luôn kiểm tra lại bằng 2 lệnh chuẩn sau:

```powershell
# 1. Build Release sạch (0 cảnh báo -Wall -Wextra) & chạy 6/6 bộ test CTest
powershell -ExecutionPolicy Bypass -File scripts\build_app.ps1 -Clean

# 2. Tạo thư mục staging (< 100 MB) và biên dịch bộ cài đơn dist\K26Flasher-Setup-1.0.0.exe
powershell -ExecutionPolicy Bypass -File scripts\package_installer.ps1
```

**Lưu ý khi đóng gói:**
- Script `package_installer.ps1` copy chính xác 5 DLL Qt tối thiểu (`Qt6Core`, `Qt6Gui`, `Qt6Widgets`, `Qt6Network`, `Qt6SerialPort`), 3 DLL MinGW, 3 plugin Qt (`qwindows.dll`, `qmodernwindowsstyle.dll`, `qico.dll`), `qt.conf`, OpenOCD tối giản, `wdi-simple.exe`, `zadig.exe` và duy nhất `docs\USER_GUIDE.md`.
- Tổng dung lượng sau cài đặt khoảng **~40.2 MB** và file bộ cài đơn `dist\K26Flasher-Setup-1.0.0.exe` khoảng **~17.1 MB** (nghiêm ngặt `< 100 MB`).
- Các script R&D (`pack_flash*`, `unpack_flash*`) và tài liệu này **không bao giờ được copy** vào `staging\` hay `dist\`.

---

## Phần 2: Hướng dẫn đóng gói `BOOT.bin` + `fsbl.elf` thành 1 file `.flash` duy nhất

App `K26Flasher.exe` phân phối ra xưởng **chỉ nhận 1 file `.flash` duy nhất** (đã ẩn chế độ chọn thư mục rời `BOOT.bin` + `fsbl.elf`). Bộ công cụ đóng gói dưới đây dùng Windows CNG (`bcrypt.dll`) và `C:\Windows\System32\tar.exe` có sẵn trên Windows 10/11 — **không cần cài Python, OpenSSL hay 7-Zip**.

### 2.1. Chuẩn bị thư mục đầu vào (`BOOT.bin` và `fsbl.elf`)

Tạo 1 thư mục riêng cho bản firmware cần phát hành (ví dụ `D:\Releases\K26_v1.2.0\`) chứa **đúng 2 file** xuất từ AMD Vitis / Bootgen:

```text
K26_v1.2.0/
├── BOOT.bin      # Ảnh khởi động ZynqMP (có header 'XLNX' tại offset 0x24, kích thước <= 62 MB)
└── fsbl.elf      # First Stage Boot Loader 64-bit AArch64 (ELF64 Little-Endian, EM_AARCH64)
```

**Yêu cầu bắt buộc với 2 file đầu vào:**
1. **`BOOT.bin`:**
   - Phải hợp lệ cho Zynq UltraScale+ MPSoC (K26 SOM), chứa đầy đủ các phân vùng thiết kế cần cho Cold Boot.
   - **Nếu `-Target qspi`:** kích thước tối đa **`<= 62 MB`** (`0x03E00000` bytes) vì app ghi bắt đầu từ offset **`0x00200000`** trên chip QSPI 64 MB (`MT25QU512`).
   - **Nếu `-Target emmc`:** kích thước tối đa **`<= 250 MB`** (app tự bọc MBR + phân vùng FAT32 `260 MB` chuẩn UG1085 / `xfsbl_sd.c` với `/BOOT.BIN` tại `LBA 3144`).
   - Script ưu tiên tìm file tên `BOOT.bin` (không phân biệt hoa thường); nếu không có sẽ lấy file `.bin` đầu tiên trong thư mục.
2. **`fsbl.elf`:**
   - Phải là file **ELF64 Little-Endian AArch64 (`e_machine = 183`)** biên dịch cho Cortex-A53 #0 của K26 SOM:
     - Gói **QSPI (`-Target qspi`)**: bật PLL, DDR4, MIO 0..5, **GQSPI**.
     - Gói **eMMC (`-Target emmc`)**: bật PLL, DDR4, **SD0 (MIO 13–22, eMMC 1.8V 8-bit)**.
   - Script tự nhận các tên: `fsbl.elf`, `zynqmp_fsbl.elf`, `fsbl_a53.elf`, hoặc file `*fsbl*.elf` / `.elf` duy nhất trong thư mục.
   - **Không cần** file `pmufw.elf` rời.

---

### 2.2. Cách 1 — Đóng gói nhanh bằng kéo-thả (`pack_flash.bat` / `pack_flash_emmc.bat`)

Cách đơn giản nhất cho kỹ sư R&D khi phát hành nhanh bằng khóa mặc định của team:

1. Mở Windows Explorer, trỏ tới thư mục `scripts\` trong repo.
2. **Kéo thư mục** chứa `BOOT.bin` + `fsbl.elf` thả trực tiếp lên:
   - **`scripts\pack_flash.bat`** → đóng gói cho **QSPI (`-Target qspi`)**.
   - **`scripts\pack_flash_emmc.bat`** → đóng gói cho **eMMC (`-Target emmc`)**.
3. Cửa sổ lệnh sẽ tự nén `BOOT.bin`, `fsbl.elf`, `manifest.json` (có trường `"target": "qspi"` hoặc `"emmc"`), mã hóa bằng khóa mặc định của team và xuất file `.flash` kèm mã **MD5**.

---

### 2.3. Cách 2 — Đóng gói bằng PowerShell (`pack_flash.ps1`, gắn Version & Target)

Khuyên dùng cho quy trình phát hành chính thức hoặc tích hợp CI/CD để gắn rõ `-Target` (`qspi` hoặc `emmc`) và `-Version`:

```powershell
# Đóng gói cho mạch QSPI (KV260 / custom QSPI):
powershell -ExecutionPolicy Bypass -File scripts\pack_flash.ps1 `
    -InputDir D:\Releases\K26_QSPI_v1.2.0 `
    -OutputFile D:\Releases\K26_QSPI_v1.2.0.flash `
    -Version "1.2.0" `
    -Target qspi

# Đóng gói cho mạch Production K26C/K26I eMMC (SD0):
powershell -ExecutionPolicy Bypass -File scripts\pack_flash.ps1 `
    -InputDir D:\Releases\K26_eMMC_v2.0.0 `
    -OutputFile D:\Releases\K26_eMMC_v2.0.0.flash `
    -Version "2.0.0" `
    -Target emmc
```

#### Bảng tham số của `scripts\pack_flash.ps1`

| Tham số | Bắt buộc | Mặc định | Mô tả |
|---|---|---|---|
| `-InputDir` | Có | — | Đường dẫn thư mục chứa `BOOT.bin` và `fsbl.elf` |
| `-OutputFile` | Không | `<InputDir>.flash` | Đường dẫn file `.flash` xuất ra |
| `-Version` | Không | `""` | Chuỗi phiên bản lưu vào `manifest.json` (ví dụ `"2.0.0"`), hiển thị trên giao diện `K26Flasher.exe` |
| `-Target` | Không | `"qspi"` | Bộ nhớ đích ghi vào `manifest.json` (`"qspi"` hoặc `"emmc"`). App đối chiếu trường này với `BOOT_MODE_POR (0xFF5E0204)` khi bấm **Start Flash** để chặn nạp nhầm! |
| `-Password` | Không | Khóa mặc định của team trong `pack_flash.ps1` | **Nên để mặc định** để khớp với `K26Flasher.exe`. Nếu truyền mật khẩu khác, app xưởng sẽ từ chối file và báo file `.flash` không hợp lệ |
| `-Iterations` | Không | `100000` | Số vòng lặp PBKDF2-HMAC-SHA256 |

Sau khi chạy xong, script in ra:
- Đường dẫn và kích thước file `.flash`
- Mã **MD5** của file `.flash` → **ghi lại mã MD5 này gửi kèm cho xưởng** để người vận hành đối chiếu trực tiếp mục `MD5:` và `Modified:` trên màn hình `K26Flasher.exe`, tránh chọn nhầm bản firmware cũ.

---

### 2.4. Mở gói kiểm tra chéo & xác thực trên app (`unpack_flash.ps1`)

Trước khi gửi file `.flash` xuống xưởng, nên kiểm chứng 2 bước sau:

#### Bước 1: Kiểm tra mở gói ngược (khớp 100% SHA-256)
```powershell
# Chạy unpack_flash.ps1 (script sẽ nhắc nhập mật khẩu an toàn, hoặc truyền -Password)
powershell -ExecutionPolicy Bypass -File scripts\unpack_flash.ps1 `
    -InputFile D:\Releases\K26_App_v1.2.0.flash `
    -OutputDir D:\Releases\verify_unpacked

# Đối chiếu hash giữa file gốc và file sau giải nén
Get-FileHash D:\Releases\K26_v1.2.0\BOOT.bin, D:\Releases\verify_unpacked\BOOT.bin -Algorithm SHA256
Get-FileHash D:\Releases\K26_v1.2.0\fsbl.elf, D:\Releases\verify_unpacked\fsbl.elf -Algorithm SHA256
```
Nếu nhập sai mật khẩu hoặc file bị sửa đổi dù chỉ 1 byte, `unpack_flash.ps1` sẽ từ chối ngay lập tức (GCM authentication fail). Sau khi kiểm tra xong, **xóa thư mục `verify_unpacked`**.

#### Bước 2: Kiểm tra trực tiếp trên `K26Flasher.exe`
1. Mở `K26Flasher.exe` → bấm **Select .flash File...** → chọn `K26_App_v1.2.0.flash`.
2. Xác nhận giao diện báo **Valid package** (kèm đúng Version nếu có truyền `-Version`), đúng ngày **Modified** và đúng chuỗi **MD5**.

---

### 2.5. Cấu trúc kỹ thuật file `.flash` & vòng đời bảo mật

File `.flash` sử dụng cấu trúc nhị phân đồng nhất giữa `src/core/FlashPackage.cpp`, `scripts/pack_flash.ps1` và `scripts/unpack_flash.ps1`:

| Offset | Độ dài | Trường dữ liệu | Giá trị / Ghi chú |
|---|---:|---|---|
| `0x00..0x07` | 8 B | Magic | `"K26FLSH\0"` |
| `0x08..0x0B` | 4 B | Version (`uint32 LE`) | `1` |
| `0x0C..0x0F` | 4 B | PBKDF2 Iterations (`uint32 LE`) | `100000` (PBKDF2-HMAC-SHA256) |
| `0x10..0x1F` | 16 B | Salt | Ngẫu nhiên 16 byte mỗi lần đóng gói |
| `0x20..0x2B` | 12 B | Nonce (IV) | Ngẫu nhiên 12 byte mỗi lần đóng gói |
| `0x2C..0x2F` | 4 B | Flags (`uint32 LE`) | `0` *(toàn bộ 48 byte `0x00..0x2F` là AAD xác thực GCM)* |
| `0x30..0x3F` | 16 B | GCM Auth Tag | Thẻ xác thực AES-256-GCM |
| `0x40..EOF` | N B | Ciphertext | Dữ liệu `.tar.gz` đã mã hóa chứa `BOOT.bin`, `fsbl.elf`, `manifest.json` |

**Cơ chế bảo mật trong `K26Flasher.exe`:**
- Khóa mặc định được làm rối tại thời điểm biên dịch (compile-time obfuscation) trong `src/core/FlashPackage.cpp` (không xuất hiện dạng chuỗi rõ trong file nhị phân `K26Flasher.exe`) và được xóa khỏi RAM ngay sau khi dẫn xuất khóa bằng `SecureZeroMemory`.
- Khi nạp, `FlashPackageSession` giải mã và giải nén vào một `QTemporaryDir` cô lập (có kiểm tra chống path-traversal khi chạy `tar.exe`), sau đó **ghi đè byte `0x00` và xóa sạch toàn bộ file tạm** ngay khi nạp xong, hủy nạp, chọn file khác hoặc đóng ứng dụng.
- Giao diện người dùng, hộp thoại `Help → About`, nhật ký nạp và `docs/USER_GUIDE.md` tuyệt đối không hiển thị đường dẫn thư mục tạm hay chi tiết thuật toán mã hóa.

---

## Phần 3: Xử lý lỗi thường gặp

| Hiện tượng / Lỗi | Nguyên nhân | Cách khắc phục |
|---|---|---|
| CMake báo `Could not find a package configuration file provided by "Qt6SerialPort"` | Chưa cài module **Qt Serial Port** trong Qt 6 | Mở Qt Maintenance Tool cài thêm `Qt 6.8.x → Additional Libraries → Qt Serial Port`, hoặc chạy `scripts\setup_devtools.ps1` |
| Lỗi link / crash lúc chạy `K26Flasher.exe` khi build bằng Qt Creator | Dùng sai phiên bản MinGW (ví dụ MinGW 11.2 cho Qt 6.8) | Đổi Kit sang **MinGW 13.1.0 64-bit** khớp ABI Qt 6.8.3 |
| `pack_flash.ps1` báo `BOOT.bin not found` hoặc `fsbl.elf not found` | Thư mục đầu vào thiếu file hoặc không có phần mở rộng `.bin` / `.elf` | Đặt đúng 2 file `BOOT.bin` và `fsbl.elf` trực tiếp trong thư mục truyền vào `-InputDir` (không lồng thêm thư mục con) |
| App báo *"not a valid K26 .flash package"* khi chọn file vừa đóng gói | File được đóng gói với `-Password` khác khóa mặc định của app, hoặc `fsbl.elf` không phải ELF64 AArch64 | Đóng gói lại bằng `pack_flash.ps1` không truyền `-Password` (dùng mặc định), và kiểm tra lại `fsbl.elf` phải là bản Cortex-A53 64-bit |
| App báo `BOOT.bin size exceeds 64 MB QSPI` | `0x00200000 + size(BOOT.bin) > 64 MB` | Giảm kích thước `BOOT.bin` xuống `<= 62 MB` (`65,011,712` bytes) |
