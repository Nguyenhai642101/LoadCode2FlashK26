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

# Shared Core static library
add_library(k26flasher_core STATIC
    src/core/FirmwareValidator.h
    src/core/FirmwareValidator.cpp
    src/core/Fat32BootImageBuilder.h
    src/core/Fat32BootImageBuilder.cpp
    src/core/FtdiProfile.h
    src/core/FtdiProfile.cpp
    src/core/DriverHelper.h
    src/core/DriverHelper.cpp
    src/core/OpenOcdClient.h
    src/core/OpenOcdClient.cpp
    src/core/FlashController.h
    src/core/FlashController.cpp
    src/core/AppSettings.h
    src/core/AppSettings.cpp
    src/core/SystemGuard.h
    src/core/SystemGuard.cpp
    src/core/FlashHistoryLogger.h
    src/core/FlashHistoryLogger.cpp
    src/core/FlashPackage.h
    src/core/FlashPackage.cpp
    src/core/SingleInstanceGuard.h
    src/core/SingleInstanceGuard.cpp
)

target_include_directories(k26flasher_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/target_flasher/src
)

target_link_libraries(k26flasher_core PUBLIC
    Qt6::Core
    Qt6::Network
)

if (WIN32)
    target_link_libraries(k26flasher_core PUBLIC setupapi shell32 bcrypt)
endif()

# Shared UI static library (linked by both K26Flasher GUI and UI tests)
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

target_link_libraries(k26flasher_ui PUBLIC
    k26flasher_core
    Qt6::Widgets
    Qt6::SerialPort
)

# Main GUI Executable
set(APP_SOURCES
    src/main.cpp
    src/resources/resources.qrc
)

if (WIN32)
    list(APPEND APP_SOURCES src/resources/app.rc)
endif()

add_executable(K26Flasher WIN32 ${APP_SOURCES})
target_link_libraries(K26Flasher PRIVATE k26flasher_ui)

if (MINGW)
    target_compile_options(k26flasher_core PRIVATE -Wall -Wextra)
    target_compile_options(k26flasher_ui PRIVATE -Wall -Wextra)
    target_compile_options(K26Flasher PRIVATE -Wall -Wextra)
    target_link_options(K26Flasher PRIVATE $<$<CONFIG:Release>:-s>)
endif()

# Automated Tests
enable_testing()
if (Qt6Test_FOUND)
    add_subdirectory(tests)
endif()
