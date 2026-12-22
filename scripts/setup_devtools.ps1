<#
.SYNOPSIS
    Downloads and installs all portable build toolchains into .tools\ inside the workspace.
    No global system installs required; end-user machines do not need any of these tools.
#>
[CmdletBinding()]
param(
    [string]$ToolsRoot = ""
)

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($ToolsRoot)) {
    $ToolsRoot = Join-Path (Split-Path -Parent $PSScriptRoot) ".tools"
}
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

New-Item -ItemType Directory -Force -Path $ToolsRoot | Out-Null
$DownloadDir = Join-Path $ToolsRoot "_downloads"
New-Item -ItemType Directory -Force -Path $DownloadDir | Out-Null

function Download-File {
    param([string]$Url, [string]$OutFile)
    if (Test-Path $OutFile) {
        Write-Host "[SKIP] Already downloaded: $OutFile"
        return
    }
    Write-Host "[GET]  $Url -> $OutFile"
    & curl.exe -fL --retry 3 --retry-delay 2 -A "K26Flasher-Builder/1.0" -o $OutFile $Url
    if ($LASTEXITCODE -ne 0) { throw "Failed to download $Url (exit $LASTEXITCODE)" }
}

function Get-LatestGitHubAsset {
    param([string]$Repo, [string]$Pattern)
    $headers = @{ "User-Agent" = "K26Flasher-Builder/1.0"; "Accept" = "application/vnd.github+json" }
    $release = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $headers
    $asset = $release.assets | Where-Object { $_.name -like $Pattern } | Select-Object -First 1
    if (-not $asset) {
        throw "No asset matching '$Pattern' found in latest release of $Repo ($($release.tag_name))"
    }
    return $asset
}

# 1. Portable Python 3.12 + aqtinstall (used to fetch official Qt 6 MinGW + CMake + Ninja)
$PythonDir = Join-Path $ToolsRoot "python"
$PythonExe = Join-Path $PythonDir "python.exe"
if (-not (Test-Path (Join-Path $PythonDir "Scripts\aqt.exe"))) {
    Write-Host "`n=== [1/6] Setting up portable Python + aqtinstall ==="
    $pyZip = Join-Path $DownloadDir "python-3.12.8-embed-amd64.zip"
    Download-File "https://www.python.org/ftp/python/3.12.8/python-3.12.8-embed-amd64.zip" $pyZip
    New-Item -ItemType Directory -Force -Path $PythonDir | Out-Null
    & tar.exe -xf $pyZip -C $PythonDir
    if ($LASTEXITCODE -ne 0) { throw "Failed extracting Python embeddable" }

    # Enable site-packages in embeddable Python
    $pthFile = Join-Path $PythonDir "python312._pth"
    $pthContent = Get-Content $pthFile -Raw
    $pthContent = $pthContent -replace '#import site', 'import site'
    Set-Content -Path $pthFile -Value $pthContent -Encoding ASCII

    $getPip = Join-Path $DownloadDir "get-pip.py"
    Download-File "https://bootstrap.pypa.io/get-pip.py" $getPip
    & $PythonExe $getPip --no-warn-script-location
    if ($LASTEXITCODE -ne 0) { throw "get-pip.py failed" }

    & $PythonExe -m pip install --no-warn-script-location --upgrade aqtinstall
    if ($LASTEXITCODE -ne 0) { throw "pip install aqtinstall failed" }
} else {
    Write-Host "[SKIP] Portable Python + aqtinstall already installed."
}
$AqtExe = Join-Path $PythonDir "Scripts\aqt.exe"

# 2. Official Qt 6.8.x MinGW + qtserialport + MinGW 13.1 + CMake + Ninja
$QtRoot = Join-Path $ToolsRoot "qt"
$QtVersion = "6.8.3"
$QtPrefix = Join-Path $QtRoot "$QtVersion\mingw_64"
if (-not (Test-Path (Join-Path $QtPrefix "bin\windeployqt.exe"))) {
    Write-Host "`n=== [2/6] Installing official Qt $QtVersion (win64_mingw + qtserialport) ==="
    New-Item -ItemType Directory -Force -Path $QtRoot | Out-Null
    & $AqtExe install-qt windows desktop $QtVersion win64_mingw -m qtserialport -O $QtRoot
    if ($LASTEXITCODE -ne 0) {
        Write-Host "Falling back to Qt 6.8.2..."
        $QtVersion = "6.8.2"
        $QtPrefix = Join-Path $QtRoot "$QtVersion\mingw_64"
        & $AqtExe install-qt windows desktop $QtVersion win64_mingw -m qtserialport -O $QtRoot
        if ($LASTEXITCODE -ne 0) { throw "aqt install-qt failed" }
    }
} else {
    Write-Host "[SKIP] Qt $QtVersion MinGW already installed."
}

$MinGwCheck = Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "g++.exe" -Recurse -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match 'mingw1310' } | Select-Object -First 1
if (-not $MinGwCheck) {
    Write-Host "`n=== [2b/6] Installing Qt MinGW 13.1.0 (matching Qt 6.8 ABI) ==="
    & $AqtExe install-tool windows desktop tools_mingw1310 qt.tools.win64_mingw1310 -O $QtRoot
    if ($LASTEXITCODE -ne 0) { throw "aqt install-tool tools_mingw1310 failed" }
    # Remove older mingw810 / mingw1120 if present
    foreach ($old in @("Tools\mingw810_64", "Tools\mingw1120_64")) {
        $oldPath = Join-Path $QtRoot $old
        if (Test-Path $oldPath) { Remove-Item -Recurse -Force $oldPath }
    }
} else {
    Write-Host "[SKIP] MinGW 13.1 already installed at $($MinGwCheck.FullName)"
}

$CmakeCheck = Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "cmake.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $CmakeCheck) {
    & $AqtExe install-tool windows desktop tools_cmake qt.tools.cmake -O $QtRoot
    if ($LASTEXITCODE -ne 0) { throw "aqt install-tool tools_cmake failed" }
}
$NinjaCheck = Get-ChildItem -Path (Join-Path $QtRoot "Tools") -Filter "ninja.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $NinjaCheck) {
    & $AqtExe install-tool windows desktop tools_ninja qt.tools.ninja -O $QtRoot
    if ($LASTEXITCODE -ne 0) { throw "aqt install-tool tools_ninja failed" }
}

# 3. xPack AArch64 bare-metal GCC (for target_flasher/k26_qspi_flasher.elf)
$Aarch64Dir = Join-Path $ToolsRoot "aarch64-gcc"
$Aarch64Check = Get-ChildItem -Path $Aarch64Dir -Filter "aarch64-none-elf-gcc.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $Aarch64Check) {
    Write-Host "`n=== [3/6] Installing xPack aarch64-none-elf-gcc ==="
    $asset = Get-LatestGitHubAsset "xpack-dev-tools/aarch64-none-elf-gcc-xpack" "*win32-x64.zip"
    $zipPath = Join-Path $DownloadDir $asset.name
    Download-File $asset.browser_download_url $zipPath
    New-Item -ItemType Directory -Force -Path $Aarch64Dir | Out-Null
    & tar.exe -xf $zipPath -C $Aarch64Dir
    if ($LASTEXITCODE -ne 0) { throw "Failed extracting aarch64-none-elf-gcc" }
} else {
    Write-Host "[SKIP] aarch64-none-elf-gcc already installed at $($Aarch64Check.FullName)"
}

# 4. xPack OpenOCD Windows x64 (bundled into K26Flasher)
$OpenOcdDir = Join-Path $ToolsRoot "openocd"
$OpenOcdCheck = Get-ChildItem -Path $OpenOcdDir -Filter "openocd.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $OpenOcdCheck) {
    Write-Host "`n=== [4/6] Installing xPack OpenOCD (Windows x64) ==="
    $asset = Get-LatestGitHubAsset "xpack-dev-tools/openocd-xpack" "*win32-x64.zip"
    $zipPath = Join-Path $DownloadDir $asset.name
    Download-File $asset.browser_download_url $zipPath
    New-Item -ItemType Directory -Force -Path $OpenOcdDir | Out-Null
    & $PythonExe -c "import zipfile, sys, os; z=zipfile.ZipFile(sys.argv[1]); [z.extract(m, sys.argv[2]) for m in z.infolist() if m.filename and not m.filename.endswith('/.')]" $zipPath $OpenOcdDir
    if ($LASTEXITCODE -ne 0) { throw "Failed extracting OpenOCD" }
} else {
    Write-Host "[SKIP] OpenOCD already installed at $($OpenOcdCheck.FullName)"
}

# 5. Official Zadig (libwdi WinUSB driver helper)
$ZadigDir = Join-Path $ToolsRoot "zadig"
$ZadigExe = Join-Path $ZadigDir "zadig.exe"
if (-not (Test-Path $ZadigExe)) {
    Write-Host "`n=== [5/6] Downloading official Zadig (WinUSB driver helper) ==="
    $asset = Get-LatestGitHubAsset "pbatard/libwdi" "zadig-*.exe"
    New-Item -ItemType Directory -Force -Path $ZadigDir | Out-Null
    Download-File $asset.browser_download_url $ZadigExe
} else {
    Write-Host "[SKIP] Zadig already downloaded at $ZadigExe"
}

# 6. Inno Setup 6 (portable/local install into .tools\innosetup)
$InnoDir = Join-Path $ToolsRoot "innosetup"
$IsccExe = Join-Path $InnoDir "ISCC.exe"
if (-not (Test-Path $IsccExe)) {
    Write-Host "`n=== [6/6] Installing Inno Setup 6 locally into .tools\innosetup ==="
    $asset = Get-LatestGitHubAsset "jrsoftware/issrc" "innosetup-*.exe"
    $innoInstaller = Join-Path $DownloadDir $asset.name
    Download-File $asset.browser_download_url $innoInstaller
    $proc = Start-Process -FilePath $innoInstaller -ArgumentList "/VERYSILENT","/CURRENTUSER","/DIR=`"$InnoDir`"","/NOICONS","/SUPPRESSMSGBOXES","/NORESTART" -Wait -PassThru
    if ($proc.ExitCode -ne 0 -or -not (Test-Path $IsccExe)) {
        throw "Inno Setup local installation failed (exit $($proc.ExitCode))"
    }
} else {
    Write-Host "[SKIP] Inno Setup already installed at $IsccExe"
}

# 7. libwdi v1.5.1 source (used by scripts\build_wdi_simple.ps1 to compile standalone wdi-simple.exe)
$LibWdiRoot = Join-Path $ToolsRoot "libwdi"
$LibWdiSrcDir = Join-Path $LibWdiRoot "libwdi-1.5.1"
if (-not (Test-Path (Join-Path $LibWdiSrcDir "libwdi\libwdi.c"))) {
    Write-Host "`n=== [7/7] Downloading libwdi v1.5.1 source (for wdi-simple.exe) ==="
    $libwdiTgz = Join-Path $DownloadDir "libwdi-1.5.1.tar.gz"
    Download-File "https://github.com/pbatard/libwdi/archive/refs/tags/v1.5.1.tar.gz" $libwdiTgz
    New-Item -ItemType Directory -Force -Path $LibWdiRoot | Out-Null
    & tar.exe -xzf $libwdiTgz -C $LibWdiRoot
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $LibWdiSrcDir "libwdi\libwdi.c"))) {
        throw "Failed extracting libwdi-1.5.1.tar.gz"
    }
} else {
    Write-Host "[SKIP] libwdi v1.5.1 source already extracted at $LibWdiSrcDir"
}

# Summary
Write-Host "`n=== All Build Toolchains Ready ==="
Write-Host "Qt6 Dir:     $((Get-ChildItem -Path $QtRoot -Filter 'windeployqt.exe' -Recurse | Select-Object -First 1).DirectoryName)"
Write-Host "MinGW g++:   $((Get-ChildItem -Path (Join-Path $QtRoot 'Tools') -Filter 'g++.exe' -Recurse | Select-Object -First 1).FullName)"
Write-Host "CMake:       $((Get-ChildItem -Path (Join-Path $QtRoot 'Tools') -Filter 'cmake.exe' -Recurse | Select-Object -First 1).FullName)"
Write-Host "Ninja:       $((Get-ChildItem -Path (Join-Path $QtRoot 'Tools') -Filter 'ninja.exe' -Recurse | Select-Object -First 1).FullName)"
Write-Host "AArch64 GCC: $((Get-ChildItem -Path $Aarch64Dir -Filter 'aarch64-none-elf-gcc.exe' -Recurse | Select-Object -First 1).FullName)"
Write-Host "OpenOCD:     $((Get-ChildItem -Path $OpenOcdDir -Filter 'openocd.exe' -Recurse | Select-Object -First 1).FullName)"
Write-Host "Zadig:       $ZadigExe"
Write-Host "Inno Setup:  $IsccExe"
Write-Host "libwdi Src:  $LibWdiSrcDir"
