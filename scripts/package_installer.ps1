<#
.SYNOPSIS
    Stages K26Flasher.exe + minimal Qt 6 DLLs + minimal OpenOCD + Zadig,
    enforces the < 100 MB size budget, and builds a single Windows installer .exe via Inno Setup.
#>
[CmdletBinding()]
param(
    [string]$ToolsRoot = "",
    [double]$MaxSizeMB = 100.0
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ToolsRoot)) {
    $ToolsRoot = Join-Path $RepoRoot ".tools"
}

$BuildDir = Join-Path $RepoRoot "build"
$AppExe = Join-Path $BuildDir "K26Flasher.exe"
if (-not (Test-Path $AppExe)) {
    throw "K26Flasher.exe not found at $AppExe. Run scripts\build_app.ps1 first."
}

$QtRoot = Join-Path $ToolsRoot "qt"
$QtBinDir = (Get-ChildItem -Path $QtRoot -Filter "Qt6Core.dll" -Recurse | Select-Object -First 1).DirectoryName
$QtPrefix = Split-Path -Parent $QtBinDir
$QtPluginsDir = Join-Path $QtPrefix "plugins"
$MinGwBin = (Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "g++.exe" -Recurse | Sort-Object { $_.FullName } -Descending | Select-Object -First 1).DirectoryName
$OpenOcdExe = (Get-ChildItem -Path (Join-Path $ToolsRoot "openocd") -Filter "openocd.exe" -Recurse | Select-Object -First 1).FullName
$OpenOcdBinDir = Split-Path -Parent $OpenOcdExe
$WdiSimpleExe = Join-Path $ToolsRoot "wdi-simple\wdi-simple.exe"
$ZadigExe = Join-Path $ToolsRoot "zadig\zadig.exe"
$IsccExe = Join-Path $ToolsRoot "innosetup\ISCC.exe"

foreach ($req in @($QtBinDir, $QtPluginsDir, $MinGwBin, $OpenOcdExe, $WdiSimpleExe, $ZadigExe, $IsccExe)) {
    if (-not (Test-Path $req)) { throw "Required tool missing: $req" }
}

$StageDir = Join-Path $RepoRoot "staging\K26Flasher"
$DistDir = Join-Path $RepoRoot "dist"
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Force -Path $StageDir, $DistDir | Out-Null

# 1. Copy K26Flasher.exe and deploy exact verified minimal Qt 6 + MinGW runtime
Copy-Item $AppExe $StageDir

Write-Host "=== Deploying verified minimal Qt 6.8 + MinGW 13.1 runtime ==="
$QtDlls = @(
    "Qt6Core.dll",
    "Qt6Gui.dll",
    "Qt6Widgets.dll",
    "Qt6Network.dll",
    "Qt6SerialPort.dll"
)
foreach ($dll in $QtDlls) {
    Copy-Item (Join-Path $QtBinDir $dll) $StageDir
}

$MinGwDlls = @(
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "libwinpthread-1.dll"
)
foreach ($dll in $MinGwDlls) {
    Copy-Item (Join-Path $MinGwBin $dll) $StageDir
}

# Required Qt 6 plugins only (Windows platform, modern style, ICO icon loader)
$PluginMap = @(
    @{ Sub = "platforms";    File = "qwindows.dll" },
    @{ Sub = "styles";       File = "qmodernwindowsstyle.dll" },
    @{ Sub = "imageformats"; File = "qico.dll" }
)
foreach ($p in $PluginMap) {
    $src = Join-Path (Join-Path $QtPluginsDir $p.Sub) $p.File
    if (Test-Path $src) {
        $dstDir = Join-Path $StageDir $p.Sub
        New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
        Copy-Item $src $dstDir
    }
}

# Write qt.conf so Qt always resolves plugins relative to K26Flasher.exe
@"
[Paths]
Plugins = .
"@ | Set-Content -Path (Join-Path $StageDir "qt.conf") -Encoding ASCII

# 2. Bundle minimal OpenOCD binaries + our K26 ZynqMP & FTDI scripts
$OcdStageBin = Join-Path $StageDir "openocd\bin"
$OcdStageScripts = Join-Path $StageDir "openocd\scripts"
New-Item -ItemType Directory -Force -Path $OcdStageBin, $OcdStageScripts | Out-Null

Copy-Item (Join-Path $OpenOcdBinDir "*.exe") $OcdStageBin
Copy-Item (Join-Path $OpenOcdBinDir "*.dll") $OcdStageBin -ErrorAction SilentlyContinue
Copy-Item (Join-Path $RepoRoot "openocd\scripts\*") $OcdStageScripts -Recurse

# Also include upstream OpenOCD FTDI interface configs in case user references them in custom .cfg
$OpenOcdUpstreamScripts = Get-ChildItem -Path (Join-Path $ToolsRoot "openocd") -Directory -Filter "scripts" -Recurse | Select-Object -First 1
if ($OpenOcdUpstreamScripts) {
    $ShareFtdi = Join-Path $StageDir "openocd\share\openocd\scripts\interface\ftdi"
    $ShareTarget = Join-Path $StageDir "openocd\share\openocd\scripts\target"
    New-Item -ItemType Directory -Force -Path $ShareFtdi, $ShareTarget | Out-Null
    Copy-Item (Join-Path $OpenOcdUpstreamScripts.FullName "interface\ftdi\*.cfg") $ShareFtdi -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $OpenOcdUpstreamScripts.FullName "target\xilinx_zynqmp.cfg") $ShareTarget -ErrorAction SilentlyContinue
}

# 3. Bundle standalone wdi-simple.exe (1-click Interface 0 WinUSB) + official Zadig fallback
$ToolsStage = Join-Path $StageDir "tools"
New-Item -ItemType Directory -Force -Path $ToolsStage | Out-Null
Copy-Item $WdiSimpleExe (Join-Path $ToolsStage "wdi-simple.exe")
Copy-Item $ZadigExe (Join-Path $ToolsStage "zadig.exe")
@"
[general]
advanced_mode = false
exit_on_success = false
log_level = 0

[device]
list_all = true
include_hubs = false
trim_whitespaces = true

[driver]
default_driver = 0
extract_only = false
"@ | Set-Content -Path (Join-Path $ToolsStage "zadig.ini") -Encoding ASCII

# 4. Copy User Guide
$DocsStage = Join-Path $StageDir "docs"
New-Item -ItemType Directory -Force -Path $DocsStage | Out-Null
Copy-Item (Join-Path $RepoRoot "docs\USER_GUIDE.md") (Join-Path $DocsStage "USER_GUIDE.md")

# 5. Measure uncompressed installed size and enforce < 100 MB budget
$UncompressedBytes = (Get-ChildItem -Path $StageDir -File -Recurse | Measure-Object -Property Length -Sum).Sum
$UncompressedMB = [math]::Round($UncompressedBytes / 1MB, 2)
Write-Host "`n=== Staging Footprint Report ==="
Get-ChildItem -Path $StageDir | ForEach-Object {
    if ($_.PSIsContainer) {
        $sz = (Get-ChildItem $_.FullName -File -Recurse | Measure-Object Length -Sum).Sum
        Write-Host ("  [DIR]  {0,-24} {1,8:N2} MB" -f $_.Name, ($sz / 1MB))
    } else {
        Write-Host ("  [FILE] {0,-24} {1,8:N2} MB" -f $_.Name, ($_.Length / 1MB))
    }
}
Write-Host ("TOTAL INSTALLED SIZE: {0:N2} MB (Limit: {1:N2} MB)" -f $UncompressedMB, $MaxSizeMB)
if ($UncompressedMB -ge $MaxSizeMB) {
    throw "SIZE BUDGET EXCEEDED: Uncompressed app is $UncompressedMB MB >= $MaxSizeMB MB!"
}

# 6. Build single standalone Windows installer .exe via Inno Setup
Write-Host "`n=== Compiling Single-File Windows Installer (Inno Setup) ==="
$IssFile = Join-Path $RepoRoot "installer\K26Flasher.iss"
& $IsccExe "/DRepoRoot=$RepoRoot" "/DStageDir=$StageDir" "/DOutputDir=$DistDir" $IssFile
if ($LASTEXITCODE -ne 0) { throw "Inno Setup compilation failed" }

$SetupExe = Join-Path $DistDir "K26Flasher-Setup-1.0.0.exe"
$SetupMB = [math]::Round((Get-Item $SetupExe).Length / 1MB, 2)
Write-Host "`n=== Packaging Complete ==="
Write-Host "Installer EXE:   $SetupExe ($SetupMB MB)"
Write-Host "Installed Size:  $UncompressedMB MB (Budget: < $MaxSizeMB MB)"
if ($SetupMB -ge $MaxSizeMB) {
    throw "Installer size ($SetupMB MB) exceeds limit ($MaxSizeMB MB)!"
}
