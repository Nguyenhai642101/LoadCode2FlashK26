<#
.SYNOPSIS
    Compiles target_flasher into target_flasher\bin\k26_qspi_flasher.elf using the local aarch64-none-elf-gcc toolchain.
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

$Gcc = Get-ChildItem -Path (Join-Path $ToolsRoot "aarch64-gcc") -Filter "aarch64-none-elf-gcc.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $Gcc) {
    throw "aarch64-none-elf-gcc.exe not found under $ToolsRoot\aarch64-gcc. Run scripts\setup_devtools.ps1 first."
}
$BinDir = $Gcc.DirectoryName
$SizeExe = Join-Path $BinDir "aarch64-none-elf-size.exe"
$ReadElfExe = Join-Path $BinDir "aarch64-none-elf-readelf.exe"

$FlasherDir = Join-Path $RepoRoot "target_flasher"
$BuildDir = Join-Path $FlasherDir "build"
$OutBinDir = Join-Path $FlasherDir "bin"
New-Item -ItemType Directory -Force -Path $BuildDir, $OutBinDir | Out-Null

$CommonFlags = @(
    "-mcpu=cortex-a53", "-mgeneral-regs-only", "-mstrict-align", "-ffreestanding", "-nostdlib",
    "-Os", "-Wall", "-Wextra", "-Werror", "-fno-builtin", "-fno-stack-protector",
    "-ffunction-sections", "-fdata-sections"
)

$Sources = @(
    @{ Src = "src\start.S";    Obj = "build\start.o" },
    @{ Src = "src\main.c";     Obj = "build\main.o" },
    @{ Src = "src\gqspi.c";    Obj = "build\gqspi.o" },
    @{ Src = "src\qspi_nor.c"; Obj = "build\qspi_nor.o" },
    @{ Src = "src\crc32.c";    Obj = "build\crc32.o" }
)

Push-Location $FlasherDir
try {
    foreach ($item in $Sources) {
        Write-Host "[CC] $($item.Src)"
        & $Gcc.FullName @CommonFlags -c $item.Src -o $item.Obj
        if ($LASTEXITCODE -ne 0) { throw "Compilation failed for $($item.Src)" }
    }

    $OutElf = "bin\k26_qspi_flasher.elf"
    $Objs = $Sources | ForEach-Object { $_.Obj }
    Write-Host "[LD] $OutElf"
    & $Gcc.FullName @CommonFlags @Objs -T linker.ld -nostdlib "-Wl,--gc-sections" "-Wl,--build-id=none" "-Wl,-z,max-page-size=0x1000" "-Wl,--no-warn-rwx-segments" -o $OutElf
    if ($LASTEXITCODE -ne 0) { throw "Linking failed for $OutElf" }

    Write-Host "`n=== k26_qspi_flasher.elf Size Report ==="
    & $SizeExe $OutElf

    # Verify entry point and OCM fit (< 64 KB)
    $hdr = & $ReadElfExe -h $OutElf | Out-String
    if ($hdr -notmatch "AArch64" -or $hdr -notmatch "0xfffc0000") {
        throw "Unexpected ELF header for ${OutElf}:`n$hdr"
    }
    $fileSize = (Get-Item $OutElf).Length
    if ($fileSize -gt 65536) {
        throw "k26_qspi_flasher.elf exceeds 64 KB ($fileSize bytes)"
    }
    Write-Host "[OK] Verified AArch64 ELF64 entry=0xfffc0000, file size=$fileSize bytes"
} finally {
    Pop-Location
}
