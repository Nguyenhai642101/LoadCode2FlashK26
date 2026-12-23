# 1. Host unit test compiling actual bare-metal target_flasher C drivers (QSPI + eMMC + CRC32)
add_executable(test_target_flasher_c
    test_target_flasher_c.cpp
    ${CMAKE_SOURCE_DIR}/target_flasher/src/gqspi.c
    ${CMAKE_SOURCE_DIR}/target_flasher/src/qspi_nor.c
    ${CMAKE_SOURCE_DIR}/target_flasher/src/sdhci.c
    ${CMAKE_SOURCE_DIR}/target_flasher/src/emmc.c
    ${CMAKE_SOURCE_DIR}/target_flasher/src/crc32.c
)
target_compile_definitions(test_target_flasher_c PRIVATE K26_HOST_TEST=1)
target_include_directories(test_target_flasher_c PRIVATE
    ${CMAKE_SOURCE_DIR}/target_flasher/src
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(test_target_flasher_c PRIVATE k26flasher_core Qt6::Test)
add_test(NAME TargetFlasherCTest COMMAND test_target_flasher_c)

# 2. Firmware Validator & CRC32 & ELF64 tests
add_executable(test_firmware_validator test_firmware_validator.cpp)
target_link_libraries(test_firmware_validator PRIVATE k26flasher_core Qt6::Test)
add_test(NAME FirmwareValidatorTest COMMAND test_firmware_validator)

# 3. OpenOCD Tcl RPC Client tests (framing, ERR propagation, instant abort, port probe)
add_executable(test_openocd_client test_openocd_client.cpp)
target_link_libraries(test_openocd_client PRIVATE k26flasher_core Qt6::Test)
add_test(NAME OpenOcdClientTest COMMAND test_openocd_client)

# 4. Full 8-step FlashController end-to-end state machine & error-path tests
add_executable(test_flash_controller test_flash_controller.cpp)
target_link_libraries(test_flash_controller PRIVATE k26flasher_core Qt6::Test)
add_test(NAME FlashControllerTest COMMAND test_flash_controller)

# 5. Qt Widgets UI & Settings & DriverHelper tests (runs offscreen without needing display)
add_executable(test_ui_components test_ui_components.cpp)
target_link_libraries(test_ui_components PRIVATE k26flasher_ui Qt6::Test)
add_test(NAME UiComponentsTest COMMAND test_ui_components)
set_tests_properties(UiComponentsTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# 6. Encrypted .flash package (CNG AES-256-GCM + PowerShell round-trip) & SingleInstanceGuard tests
add_executable(test_flash_package test_flash_package.cpp)
target_link_libraries(test_flash_package PRIVATE k26flasher_core Qt6::Test)
add_test(NAME FlashPackageTest COMMAND test_flash_package)
