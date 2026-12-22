<#
.SYNOPSIS
    Configures, compiles (Release), and runs automated CTest suites for K26Flasher.
#>
[CmdletBinding()]
param(
    [string]$ToolsRoot = "",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ToolsRoot)) {
    $ToolsRoot = Join-Path $RepoRoot ".tools"
}

$QtRoot = Join-Path $ToolsRoot "qt"
$QtBinDir = (Get-ChildItem -Path $QtRoot -Filter "windeployqt.exe" -Recurse | Select-Object -First 1).DirectoryName
if (-not $QtBinDir) { throw "Qt6 not found under $QtRoot. Run scripts\setup_devtools.ps1 first." }
$QtPrefix = Split-Path -Parent $QtBinDir

$MinGwGxx = Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "g++.exe" -Recurse |
            Sort-Object { $_.FullName } -Descending | Select-Object -First 1
if (-not $MinGwGxx) { throw "MinGW g++.exe not found under $QtRoot\Tools." }
$MinGwBin = $MinGwGxx.DirectoryName

$CmakeExe = (Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "cmake.exe" -Recurse | Select-Object -First 1).FullName
$CtestExe = Join-Path (Split-Path -Parent $CmakeExe) "ctest.exe"
$NinjaExe = (Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "ninja.exe" -Recurse | Select-Object -First 1).FullName

# Ensure target flasher ELF exists before building resources.qrc
$FlasherElf = Join-Path $RepoRoot "target_flasher\bin\k26_qspi_flasher.elf"
if (-not (Test-Path $FlasherElf)) {
    Write-Host "target_flasher\bin\k26_qspi_flasher.elf not found; building it first..."
    & (Join-Path $PSScriptRoot "build_flasher.ps1") -ToolsRoot $ToolsRoot
}

$BuildDir = Join-Path $RepoRoot "build"
if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}

# Prepend MinGW & Qt bin directories to PATH for build & ctest runtime
$env:PATH = "$MinGwBin;$QtBinDir;$(Split-Path -Parent $NinjaExe);$env:PATH"

Write-Host "=== Configuring K26Flasher (Release / Ninja) ==="
Write-Host "QtPrefix: $QtPrefix"
Write-Host "MinGW:    $MinGwBin"

& $CmakeExe -S $RepoRoot -B $BuildDir -G Ninja `
    "-DCMAKE_BUILD_TYPE=Release" `
    "-DCMAKE_PREFIX_PATH=$QtPrefix" `
    "-DCMAKE_C_COMPILER=$($MinGwBin)\gcc.exe" `
    "-DCMAKE_CXX_COMPILER=$($MinGwBin)\g++.exe" `
    "-DCMAKE_MAKE_PROGRAM=$NinjaExe"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }

Write-Host "`n=== Compiling K26Flasher & Tests ==="
& $CmakeExe --build $BuildDir --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed" }

Write-Host "`n=== Running Automated Tests (CTest) ==="
& $CtestExe --test-dir $BuildDir --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Automated tests failed" }

$AppExe = Join-Path $BuildDir "K26Flasher.exe"
Write-Host "`n[OK] Built $AppExe ($((Get-Item $AppExe).Length) bytes) and all tests passed!"
