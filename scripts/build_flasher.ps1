<#
.SYNOPSIS
    Compiles target_flasher into BOTH target_flasher\bin\k26_qspi_flasher.elf and
    target_flasher\bin\k26_emmc_flasher.elf using the local aarch64-none-elf-gcc toolchain
    with mandatory -mstrict-align (MMU-off ARMv8 Device-nGnRnE safety).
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

$AllSources = @(
    @{ Src = "src\start.S";     Obj = "build\start.o" },
    @{ Src = "src\crc32.c";     Obj = "build\crc32.o" },
    @{ Src = "src\main.c";      Obj = "build\main.o" },
    @{ Src = "src\gqspi.c";     Obj = "build\gqspi.o" },
    @{ Src = "src\qspi_nor.c";  Obj = "build\qspi_nor.o" },
    @{ Src = "src\main_emmc.c"; Obj = "build\main_emmc.o" },
    @{ Src = "src\sdhci.c";     Obj = "build\sdhci.o" },
    @{ Src = "src\emmc.c";      Obj = "build\emmc.o" }
)

$Targets = @(
    @{
        Name = "k26_qspi_flasher.elf"
        Out  = "bin\k26_qspi_flasher.elf"
        Objs = @("build\start.o", "build\main.o", "build\gqspi.o", "build\qspi_nor.o", "build\crc32.o")
    },
    @{
        Name = "k26_emmc_flasher.elf"
        Out  = "bin\k26_emmc_flasher.elf"
        Objs = @("build\start.o", "build\main_emmc.o", "build\sdhci.o", "build\emmc.o", "build\crc32.o")
    }
)

Push-Location $FlasherDir
try {
    foreach ($item in $AllSources) {
        Write-Host "[CC] $($item.Src)"
        & $Gcc.FullName @CommonFlags -c $item.Src -o $item.Obj
        if ($LASTEXITCODE -ne 0) { throw "Compilation failed for $($item.Src)" }
    }

    foreach ($t in $Targets) {
        $OutElf = $t.Out
        $Objs = $t.Objs
        Write-Host "[LD] $OutElf"
        & $Gcc.FullName @CommonFlags @Objs -T linker.ld -nostdlib "-Wl,--gc-sections" "-Wl,--build-id=none" "-Wl,-z,max-page-size=0x1000" "-Wl,--no-warn-rwx-segments" -o $OutElf
        if ($LASTEXITCODE -ne 0) { throw "Linking failed for $OutElf" }

        Write-Host "`n=== $($t.Name) Size Report ==="
        & $SizeExe $OutElf

        # Verify entry point and OCM fit (< 64 KB)
        $hdr = & $ReadElfExe -h $OutElf | Out-String
        if ($hdr -notmatch "AArch64" -or $hdr -notmatch "0xfffc0000") {
            throw "Unexpected ELF header for ${OutElf}:`n$hdr"
        }
        $fileSize = (Get-Item $OutElf).Length
        if ($fileSize -gt 65536) {
            throw "$($t.Name) exceeds 64 KB ($fileSize bytes)"
        }
        Write-Host "[OK] Verified $($t.Name): AArch64 ELF64 entry=0xfffc0000, file size=$fileSize bytes"
    }
} finally {
    Pop-Location
}
