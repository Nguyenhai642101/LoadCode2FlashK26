<#
.SYNOPSIS
    [R&D ONLY - DO NOT DISTRIBUTE TO FACTORY]
    Packs a folder containing BOOT.bin and fsbl.elf into an AES-256-GCM encrypted .flash package
    using Windows native CNG (bcrypt.dll) and tar.exe (zero external dependencies).
.EXAMPLE
    .\scripts\pack_flash.ps1 -InputDir .\release_v1.2 -OutputFile .\K26_v1.2.flash -Version "1.2.0" -Target qspi
    .\scripts\pack_flash.ps1 -InputDir .\release_emmc -OutputFile .\K26_eMMC_v1.2.flash -Version "1.2.0" -Target emmc
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$InputDir,

    [Parameter(Position = 1)]
    [string]$OutputFile = "",

    [string]$Version = "",

    [ValidateSet("qspi", "emmc")]
    [string]$Target = "qspi",

    [string]$Password = "Tldk01#K1",

    [uint32]$Iterations = 100000
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -Path $InputDir -PathType Container)) {
    throw "Input directory not found: $InputDir"
}

$InputDirFull = (Resolve-Path $InputDir).Path
$Files = Get-ChildItem -Path $InputDirFull -File

$BootFile = $Files | Where-Object { $_.Name -ieq "BOOT.bin" } | Select-Object -First 1
if (-not $BootFile) {
    $BootFile = $Files | Where-Object { $_.Extension -ieq ".bin" } | Select-Object -First 1
}
$FsblFile = $Files | Where-Object { $_.Name -ieq "fsbl.elf" } | Select-Object -First 1
if (-not $FsblFile) {
    $FsblFile = $Files | Where-Object { $_.Name -match 'fsbl' -and $_.Extension -ieq ".elf" } | Select-Object -First 1
}
if (-not $FsblFile) {
    $FsblFile = $Files | Where-Object { $_.Extension -ieq ".elf" } | Select-Object -First 1
}

if (-not $BootFile) { throw "BOOT.bin not found in $InputDirFull" }
if (-not $FsblFile) { throw "fsbl.elf not found in $InputDirFull" }

if ([string]::IsNullOrWhiteSpace($OutputFile)) {
    $FolderName = Split-Path -Leaf $InputDirFull
    $ParentDir = Split-Path -Parent $InputDirFull
    $OutputFile = Join-Path $ParentDir "$FolderName.flash"
}
$OutputFileFull = [System.IO.Path]::GetFullPath($OutputFile)
$OutParent = Split-Path -Parent $OutputFileFull
if ($OutParent -and -not (Test-Path $OutParent)) {
    New-Item -ItemType Directory -Force -Path $OutParent | Out-Null
}

# Inline Windows CNG (bcrypt.dll) AES-256-GCM + PBKDF2-HMAC-SHA256 helper (works on PowerShell 5.1 & 7+)
if (-not ("K26FlashCryptoCng" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class K26FlashCryptoCng {
    private const uint BCRYPT_ALG_HANDLE_HMAC_FLAG = 0x00000008;
    private const uint BCRYPT_USE_SYSTEM_PREFERRED_RNG = 0x00000002;
    private const uint BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION = 1;

    [StructLayout(LayoutKind.Sequential)]
    private struct BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO {
        public int cbSize;
        public uint dwInfoVersion;
        public IntPtr pbNonce;
        public int cbNonce;
        public IntPtr pbAuthData;
        public int cbAuthData;
        public IntPtr pbTag;
        public int cbTag;
        public IntPtr pbMacContext;
        public int cbMacContext;
        public int cbAAD;
        public long cbData;
        public uint dwFlags;
    }

    [DllImport("bcrypt.dll", CharSet = CharSet.Unicode)]
    private static extern int BCryptOpenAlgorithmProvider(out IntPtr phAlgorithm, string pszAlgId, string pszImplementation, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptCloseAlgorithmProvider(IntPtr hAlgorithm, uint dwFlags);

    [DllImport("bcrypt.dll", CharSet = CharSet.Unicode)]
    private static extern int BCryptSetProperty(IntPtr hObject, string pszProperty, byte[] pbInput, int cbInput, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptGenerateSymmetricKey(IntPtr hAlgorithm, out IntPtr phKey, IntPtr pbKeyObject, int cbKeyObject, byte[] pbSecret, int cbSecret, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptDestroyKey(IntPtr hKey);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptGenRandom(IntPtr hAlgorithm, byte[] pbBuffer, int cbBuffer, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptDeriveKeyPBKDF2(IntPtr hPrf, byte[] pbPassword, int cbPassword, byte[] pbSalt, int cbSalt, ulong cIterations, byte[] pbDerivedKey, int cbDerivedKey, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptEncrypt(IntPtr hKey, byte[] pbInput, int cbInput, ref BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO pPaddingInfo, byte[] pbIV, int cbIV, byte[] pbOutput, int cbOutput, out int pcbResult, uint dwFlags);

    private static void Check(int status, string op) {
        if (status != 0) throw new InvalidOperationException(op + " failed with NTSTATUS 0x" + status.ToString("X8"));
    }

    public static byte[] EncryptFlashPackage(byte[] plaintext, string password, uint iterations) {
        byte[] pwBytes = Encoding.UTF8.GetBytes(password);
        byte[] salt = new byte[16];
        byte[] nonce = new byte[12];
        byte[] tag = new byte[16];
        byte[] key32 = new byte[32];

        Check(BCryptGenRandom(IntPtr.Zero, salt, salt.Length, BCRYPT_USE_SYSTEM_PREFERRED_RNG), "BCryptGenRandom(salt)");
        Check(BCryptGenRandom(IntPtr.Zero, nonce, nonce.Length, BCRYPT_USE_SYSTEM_PREFERRED_RNG), "BCryptGenRandom(nonce)");

        IntPtr hPrf = IntPtr.Zero, hAes = IntPtr.Zero, hKey = IntPtr.Zero;
        GCHandle hNonce = default(GCHandle), hAad = default(GCHandle), hTag = default(GCHandle);
        try {
            Check(BCryptOpenAlgorithmProvider(out hPrf, "SHA256", null, BCRYPT_ALG_HANDLE_HMAC_FLAG), "OpenSHA256");
            Check(BCryptDeriveKeyPBKDF2(hPrf, pwBytes, pwBytes.Length, salt, salt.Length, iterations, key32, key32.Length, 0), "PBKDF2");

            Check(BCryptOpenAlgorithmProvider(out hAes, "AES", null, 0), "OpenAES");
            byte[] gcmMode = Encoding.Unicode.GetBytes("ChainingModeGCM\0");
            Check(BCryptSetProperty(hAes, "ChainingMode", gcmMode, gcmMode.Length, 0), "SetGCM");
            Check(BCryptGenerateSymmetricKey(hAes, out hKey, IntPtr.Zero, 0, key32, key32.Length, 0), "GenKey");

            // 48-byte contiguous AAD header: Magic(8) + Version(4) + Iterations(4) + Salt(16) + Nonce(12) + Flags(4)
            byte[] aad = new byte[48];
            byte[] magic = new byte[] { (byte)'K', (byte)'2', (byte)'6', (byte)'F', (byte)'L', (byte)'S', (byte)'H', 0 };
            Buffer.BlockCopy(magic, 0, aad, 0, 8);
            Buffer.BlockCopy(BitConverter.GetBytes((uint)1), 0, aad, 8, 4);
            Buffer.BlockCopy(BitConverter.GetBytes(iterations), 0, aad, 12, 4);
            Buffer.BlockCopy(salt, 0, aad, 16, 16);
            Buffer.BlockCopy(nonce, 0, aad, 32, 12);
            Buffer.BlockCopy(BitConverter.GetBytes((uint)0), 0, aad, 44, 4);

            byte[] ciphertext = new byte[plaintext.Length];
            hNonce = GCHandle.Alloc(nonce, GCHandleType.Pinned);
            hAad = GCHandle.Alloc(aad, GCHandleType.Pinned);
            hTag = GCHandle.Alloc(tag, GCHandleType.Pinned);

            var authInfo = new BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO {
                cbSize = Marshal.SizeOf(typeof(BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO)),
                dwInfoVersion = BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION,
                pbNonce = hNonce.AddrOfPinnedObject(),
                cbNonce = nonce.Length,
                pbAuthData = hAad.AddrOfPinnedObject(),
                cbAuthData = aad.Length,
                pbTag = hTag.AddrOfPinnedObject(),
                cbTag = tag.Length
            };

            int cbResult = 0;
            Check(BCryptEncrypt(hKey, plaintext, plaintext.Length, ref authInfo, null, 0, ciphertext, ciphertext.Length, out cbResult, 0), "AES-GCM Encrypt");

            byte[] output = new byte[64 + cbResult];
            Buffer.BlockCopy(aad, 0, output, 0, 48);
            Buffer.BlockCopy(tag, 0, output, 48, 16);
            Buffer.BlockCopy(ciphertext, 0, output, 64, cbResult);
            return output;
        } finally {
            Array.Clear(key32, 0, key32.Length);
            Array.Clear(pwBytes, 0, pwBytes.Length);
            if (hNonce.IsAllocated) hNonce.Free();
            if (hAad.IsAllocated) hAad.Free();
            if (hTag.IsAllocated) hTag.Free();
            if (hKey != IntPtr.Zero) BCryptDestroyKey(hKey);
            if (hAes != IntPtr.Zero) BCryptCloseAlgorithmProvider(hAes, 0);
            if (hPrf != IntPtr.Zero) BCryptCloseAlgorithmProvider(hPrf, 0);
        }
    }
}
"@
}

$TempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("k26_pack_" + [Guid]::NewGuid().ToString("N"))
$PayloadDir = Join-Path $TempRoot "payload"
New-Item -ItemType Directory -Force -Path $PayloadDir | Out-Null

try {
    Copy-Item -Path $BootFile.FullName -Destination (Join-Path $PayloadDir "BOOT.bin")
    Copy-Item -Path $FsblFile.FullName -Destination (Join-Path $PayloadDir "fsbl.elf")

    $BootMd5 = (Get-FileHash -Path $BootFile.FullName -Algorithm MD5).Hash
    $FsblMd5 = (Get-FileHash -Path $FsblFile.FullName -Algorithm MD5).Hash
    $BootSha256 = (Get-FileHash -Path $BootFile.FullName -Algorithm SHA256).Hash
    $FsblSha256 = (Get-FileHash -Path $FsblFile.FullName -Algorithm SHA256).Hash

    $ManifestObj = [ordered]@{
        version      = if ([string]::IsNullOrWhiteSpace($Version)) { Split-Path -Leaf $InputDirFull } else { $Version }
        target       = $Target.ToLowerInvariant()
        buildDate    = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
        bootBin      = "BOOT.bin"
        fsblElf      = "fsbl.elf"
        bootBinBytes = $BootFile.Length
        fsblElfBytes = $FsblFile.Length
        bootBinMd5   = $BootMd5
        fsblElfMd5   = $FsblMd5
        bootBinSha256 = $BootSha256
        fsblElfSha256 = $FsblSha256
    }
    $ManifestJson = $ManifestObj | ConvertTo-Json -Depth 3
    [System.IO.File]::WriteAllText((Join-Path $PayloadDir "manifest.json"), $ManifestJson, [System.Text.UTF8Encoding]::new($false))

    $TarPath = Join-Path $TempRoot "firmware.tar.gz"
    & tar.exe -czf $TarPath -C $PayloadDir BOOT.bin fsbl.elf manifest.json
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $TarPath)) {
        throw "tar.exe failed creating archive (exit $LASTEXITCODE)"
    }

    $PlainBytes = [System.IO.File]::ReadAllBytes($TarPath)
    $Encrypted = [K26FlashCryptoCng]::EncryptFlashPackage($PlainBytes, $Password, $Iterations)
    [System.IO.File]::WriteAllBytes($OutputFileFull, $Encrypted)

    $OutMd5 = (Get-FileHash -Path $OutputFileFull -Algorithm MD5).Hash
    $OutSha256 = (Get-FileHash -Path $OutputFileFull -Algorithm SHA256).Hash
    Write-Host "=== K26 .flash Package Created Successfully ==="
    Write-Host "Output File: $OutputFileFull ($($Encrypted.Length) bytes)"
    Write-Host "Target Media: $($Target.ToUpperInvariant())"
    Write-Host "BOOT.bin:    $($BootFile.Name) ($($BootFile.Length) B | MD5: $BootMd5)"
    Write-Host "fsbl.elf:    $($FsblFile.Name) ($($FsblFile.Length) B | MD5: $FsblMd5)"
    Write-Host "Package MD5: $OutMd5"
    Write-Host "Package SHA: $OutSha256"
} finally {
    if (Test-Path $TempRoot) {
        Remove-Item -Recurse -Force $TempRoot
    }
}
