@echo off
REM ============================================================================
REM  [R&D ONLY] Drag and drop a folder containing BOOT.bin & fsbl.elf (SD0 eMMC)
REM  onto this file to build an eMMC-targeted .flash package (-Target emmc).
REM ============================================================================
if "%~1"=="" (
    echo Drag and drop a folder containing BOOT.bin and fsbl.elf onto this script.
    echo Usage: pack_flash_emmc.bat ^<firmware_folder^> [output.flash]
    pause
    exit /b 1
)

if "%~2"=="" (
    powershell -ExecutionPolicy Bypass -File "%~dp0pack_flash.ps1" -InputDir "%~1" -Target emmc
) else (
    powershell -ExecutionPolicy Bypass -File "%~dp0pack_flash.ps1" -InputDir "%~1" -OutputFile "%~2" -Target emmc
)

if errorlevel 1 (
    echo.
    echo [FAILED] Could not create eMMC .flash package.
    pause
    exit /b 1
)
echo.
pause
