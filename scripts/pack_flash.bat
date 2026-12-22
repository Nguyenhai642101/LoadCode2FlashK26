@echo off
REM ============================================================================
REM  [R&D ONLY] Drag and drop a folder containing BOOT.bin & fsbl.elf onto this
REM  file to automatically build an encrypted .flash package.
REM ============================================================================
if "%~1"=="" (
    echo Drag and drop a folder containing BOOT.bin and fsbl.elf onto this script.
    echo Usage: pack_flash.bat ^<firmware_folder^> [output.flash]
    pause
    exit /b 1
)

if "%~2"=="" (
    powershell -ExecutionPolicy Bypass -File "%~dp0pack_flash.ps1" -InputDir "%~1"
) else (
    powershell -ExecutionPolicy Bypass -File "%~dp0pack_flash.ps1" -InputDir "%~1" -OutputFile "%~2"
)

if errorlevel 1 (
    echo.
    echo [FAILED] Could not create .flash package.
    pause
    exit /b 1
)
echo.
pause
