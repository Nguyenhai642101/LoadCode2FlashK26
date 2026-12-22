<#
.SYNOPSIS
    Compiles standalone 64-bit wdi-simple.exe (Windows 10/11 Inbox WinUSB) from libwdi v1.5.1
    using the local portable MinGW 13.1.0 compiler. Zero WDK required.
#>
[CmdletBinding()]
param(
    [string]$ToolsRoot = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ToolsRoot)) {
    $ToolsRoot = Join-Path $RepoRoot ".tools"
}

$MinGwGcc = Get-ChildItem -Path (Join-Path $ToolsRoot "qt\Tools") -Filter "gcc.exe" -Recurse |
            Where-Object { $_.FullName -match 'mingw1310' } | Select-Object -First 1
if (-not $MinGwGcc) {
    $MinGwGcc = Get-ChildItem -Path (Join-Path $ToolsRoot "qt\Tools") -Filter "gcc.exe" -Recurse | Select-Object -First 1
}
if (-not $MinGwGcc) { throw "MinGW gcc.exe not found under $ToolsRoot\qt\Tools" }
$MinGwBin = $MinGwGcc.DirectoryName
$GccExe = $MinGwGcc.FullName
$WindresExe = Join-Path $MinGwBin "windres.exe"

$LibWdiSrc = Join-Path $ToolsRoot "libwdi\libwdi-1.5.1"
if (-not (Test-Path (Join-Path $LibWdiSrc "libwdi\libwdi.c"))) {
    throw "libwdi source not found at $LibWdiSrc"
}

$BuildRoot = Join-Path $ToolsRoot "wdi-simple\build"
$OutDir = Join-Path $ToolsRoot "wdi-simple"
if (Test-Path $BuildRoot) { Remove-Item -Recurse -Force $BuildRoot }
New-Item -ItemType Directory -Force -Path $BuildRoot, $OutDir | Out-Null

# Copy source into clean build tree so original archive stays pristine
Copy-Item (Join-Path $LibWdiSrc "libwdi") (Join-Path $BuildRoot "libwdi") -Recurse
Copy-Item (Join-Path $LibWdiSrc "examples") (Join-Path $BuildRoot "examples") -Recurse

# Patch winusb.inf.in & winusb.cat.in for Windows 10/11 Inbox WinUSB (no legacy Win7 coinstallers)
$InfInPath = Join-Path $BuildRoot "libwdi\winusb.inf.in"
$InfContent = Get-Content $InfInPath -Raw
$InfContent = $InfContent -replace '(?ms)\[USB_Install\.NTamd64\.CoInstallers\].*?\[USB_Install\.NTarm64\.CoInstallers\]', "[USB_Install.NTamd64.CoInstallers]`r`n;`r`n`r`n[USB_Install.NTarm64.CoInstallers]"
$InfContent = $InfContent -replace '(?ms)\[SourceDisksFiles\.amd64\].*?\[SourceDisksFiles\.arm64\]', "[SourceDisksFiles.amd64]`r`n;`r`n`r`n[SourceDisksFiles.arm64]"
Set-Content -Path $InfInPath -Value $InfContent -NoNewline -Encoding ASCII

$CatInPath = Join-Path $BuildRoot "libwdi\winusb.cat.in"
Set-Content -Path $CatInPath -Value "# Windows 10/11 Inbox WinUSB (INF-only catalog)`r`n" -NoNewline -Encoding ASCII

# Patch libwdi.c so wdi_is_driver_supported(WDI_WINUSB) returns TRUE for Inbox WinUSB
$LibWdiCPath = Join-Path $BuildRoot "libwdi\libwdi.c"
$LibWdiC = Get-Content $LibWdiCPath -Raw
$LibWdiC = $LibWdiC -replace '#if defined\(WDK_DIR\)(\r?\n\s*return TRUE;)', '#if defined(WDK_DIR) || defined(K26_INBOX_WINUSB)$1'
# Also set sensible WinUSB driver_version fallback (10.0.19041.1) when no coinstaller DLL is embedded
$LibWdiC = $LibWdiC -replace '(\tcase WDI_WINUSB:\r?\n)#if defined\(WDK_DIR\) \|\| defined\(K26_INBOX_WINUSB\)', "`$1#if defined(K26_INBOX_WINUSB)`r`n`t`tif (driver_info != NULL) { driver_info->dwFileVersionMS = 0x000A0000; driver_info->dwFileVersionLS = 0x4A610001; }`r`n`t`treturn TRUE;`r`n#elif defined(WDK_DIR)"
Set-Content -Path $LibWdiCPath -Value $LibWdiC -NoNewline -Encoding ASCII

# Patch embedder.h to accept K26_INBOX_WINUSB without legacy WDK_DIR
$EmbedderHPath = Join-Path $BuildRoot "libwdi\embedder.h"
$EmbedderH = Get-Content $EmbedderHPath -Raw
$EmbedderH = $EmbedderH -replace '&& !defined\(LIBUSBK_DIR\)', '&& !defined(LIBUSBK_DIR) && !defined(K26_INBOX_WINUSB)'
Set-Content -Path $EmbedderHPath -Value $EmbedderH -NoNewline -Encoding ASCII

# Generate config.h for MinGW x64 + Windows 10/11 Inbox WinUSB
$ConfigH = @"
#pragma once
#define OPT_M64 1
#define K26_INBOX_WINUSB 1
#define WDF_VER 1011
#define ENABLE_DEBUG_LOGGING 0
#define _GNU_SOURCE 1
#define COBJMACROS 1
"@
Set-Content -Path (Join-Path $BuildRoot "config.h") -Value $ConfigH -Encoding ASCII

$env:PATH = "$MinGwBin;$env:PATH"
$BaseFlags = @(
    "-m64", "-D_WIN64", "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00",
    "-D_WIN32_IE=0x0700", "-DCOBJMACROS", "-DUNICODE", "-D_UNICODE",
    "-Os", "-I$BuildRoot", "-I$BuildRoot\libwdi",
    "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-stringop-truncation"
)

Push-Location (Join-Path $BuildRoot "libwdi")
try {
    # 1. Build static installer_x64.exe (embedded inside wdi-simple.exe)
    Write-Host "[1/4] Compiling installer_x64.exe..."
    & $GccExe @BaseFlags installer.c -static -s -lsetupapi -lnewdev -lole32 -o installer_x64.exe
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling installer_x64.exe" }

    # 2. Build & run embedder.exe -> generates embedded.h
    Write-Host "[2/4] Building & running embedder.exe -> embedded.h..."
    & $GccExe -I.. -I. -Os embedder.c -o embedder.exe
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling embedder.exe" }
    & .\embedder.exe embedded.h
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path "embedded.h")) { throw "embedder.exe failed" }

    # 3. Compile libwdi objects & resources
    Write-Host "[3/4] Compiling libwdi core..."
    & $WindresExe -I $BuildRoot -I $BuildRoot\libwdi -i libwdi.rc -o libwdi_rc.o
    if ($LASTEXITCODE -ne 0) { throw "windres libwdi.rc failed" }

    $LibSources = @("logging.c", "tokenizer.c", "vid_data.c", "pki.c", "libwdi_dlg.c", "libwdi.c")
    $LibObjs = @("libwdi_rc.o")
    foreach ($s in $LibSources) {
        $obj = $s -replace '\.c$', '.o'
        & $GccExe @BaseFlags -c $s -o $obj
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $s" }
        $LibObjs += $obj
    }

    # 4. Compile examples/wdi-simple.c + link static standalone wdi-simple.exe
    Write-Host "[4/4] Compiling & linking standalone wdi-simple.exe..."
    Push-Location (Join-Path $BuildRoot "examples")
    try {
        & $WindresExe -I $BuildRoot -I $BuildRoot\examples -i wdi-simple.rc -o wdi-simple_rc.o
        if ($LASTEXITCODE -ne 0) { throw "windres wdi-simple.rc failed" }

        $OutExe = Join-Path $OutDir "wdi-simple.exe"
        $FullLibObjs = $LibObjs | ForEach-Object { Join-Path $BuildRoot "libwdi\$_" }
        & $GccExe @BaseFlags wdi-simple.c wdi-simple_rc.o @FullLibObjs `
            -static -s -lsetupapi -lole32 -lntdll -lcrypt32 -lwintrust -o $OutExe
        if ($LASTEXITCODE -ne 0) { throw "Failed linking wdi-simple.exe" }
    } finally {
        Pop-Location
    }

    $OutExe = Join-Path $OutDir "wdi-simple.exe"
    Write-Host "[OK] Built $OutExe ($((Get-Item $OutExe).Length) bytes)"

    # Smoke-test extraction of Interface 0 WinUSB INF (no admin/device needed for --extract)
    $ExtDir = Join-Path $BuildRoot "_extract_smoke"
    & $OutExe --type 0 --vid 0x0403 --pid 0x6011 --iid 0 --name "K26 JTAG (Interface 0)" --inf "k26_jtag_winusb.inf" --dest $ExtDir --extract
    if ($LASTEXITCODE -ne 0) { throw "wdi-simple.exe --extract smoke test failed (exit $LASTEXITCODE)" }
    $GenInf = Join-Path $ExtDir "k26_jtag_winusb.inf"
    if (-not (Test-Path $GenInf)) { throw "Expected INF not created: $GenInf" }
    $InfText = Get-Content $GenInf -Raw
    if ($InfText -notmatch "VID_0403&PID_6011&MI_00" -or $InfText -notmatch "Include\s*=\s*winusb\.inf") {
        throw "Generated INF missing expected Interface 0 WinUSB directives!`n$InfText"
    }
    Write-Host "[OK] Verified generated INF targets strictly USB\VID_0403&PID_6011&MI_00 with Windows Inbox WinUSB!"
} finally {
    Pop-Location
}
