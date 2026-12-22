<#
.SYNOPSIS
    [R&D ONLY - DO NOT DISTRIBUTE TO FACTORY]
    Decrypts and extracts an encrypted K26 .flash package back into BOOT.bin, fsbl.elf,
    and manifest.json using Windows native CNG (bcrypt.dll) and tar.exe.
.EXAMPLE
    .\scripts\unpack_flash.ps1 -InputFile .\K26_v1.2.flash -OutputDir .\unpacked -Password "Tldk01#K1"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$InputFile,

    [Parameter(Position = 1)]
    [string]$OutputDir = "",

    [string]$Password = ""
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -Path $InputFile -PathType Leaf)) {
    throw "Input .flash file not found: $InputFile"
}
$InputFileFull = (Resolve-Path $InputFile).Path

if ([string]::IsNullOrEmpty($Password)) {
    $Sec = Read-Host -Prompt "Enter password to decrypt .flash package" -AsSecureString
    $Bstr = [System.Runtime.InteropServices.Marshal]::SecureStringToBSTR($Sec)
    try {
        $Password = [System.Runtime.InteropServices.Marshal]::PtrToStringAuto($Bstr)
    } finally {
        [System.Runtime.InteropServices.Marshal]::ZeroFreeBSTR($Bstr)
    }
}
if ([string]::IsNullOrEmpty($Password)) {
    throw "Password is required to unpack a .flash file."
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $BaseName = [System.IO.Path]::GetFileNameWithoutExtension($InputFileFull)
    $ParentDir = Split-Path -Parent $InputFileFull
    $OutputDir = Join-Path $ParentDir "${BaseName}_unpacked"
}
$OutputDirFull = [System.IO.Path]::GetFullPath($OutputDir)

if (-not ("K26FlashDecryptCng" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class K26FlashDecryptCng {
    private const uint BCRYPT_ALG_HANDLE_HMAC_FLAG = 0x00000008;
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
    private static extern int BCryptDeriveKeyPBKDF2(IntPtr hPrf, byte[] pbPassword, int cbPassword, byte[] pbSalt, int cbSalt, ulong cIterations, byte[] pbDerivedKey, int cbDerivedKey, uint dwFlags);

    [DllImport("bcrypt.dll")]
    private static extern int BCryptDecrypt(IntPtr hKey, byte[] pbInput, int cbInput, ref BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO pPaddingInfo, byte[] pbIV, int cbIV, byte[] pbOutput, int cbOutput, out int pcbResult, uint dwFlags);

    public static byte[] DecryptFlashPackage(byte[] pkg, string password) {
        if (pkg == null || pkg.Length <= 64) {
            throw new InvalidOperationException("Not a valid K26 .flash file (too small).");
        }
        byte[] expectedMagic = new byte[] { (byte)'K', (byte)'2', (byte)'6', (byte)'F', (byte)'L', (byte)'S', (byte)'H', 0 };
        for (int i = 0; i < 8; i++) {
            if (pkg[i] != expectedMagic[i]) throw new InvalidOperationException("Not a valid K26 .flash file (bad magic).");
        }
        uint version = BitConverter.ToUInt32(pkg, 8);
        uint iterations = BitConverter.ToUInt32(pkg, 12);
        if (version != 1 || iterations < 10000 || iterations > 10000000) {
            throw new InvalidOperationException("Unsupported or corrupted .flash header.");
        }

        byte[] aad = new byte[48];
        byte[] salt = new byte[16];
        byte[] nonce = new byte[12];
        byte[] tag = new byte[16];
        byte[] cipher = new byte[pkg.Length - 64];
        Buffer.BlockCopy(pkg, 0, aad, 0, 48);
        Buffer.BlockCopy(pkg, 16, salt, 0, 16);
        Buffer.BlockCopy(pkg, 32, nonce, 0, 12);
        Buffer.BlockCopy(pkg, 48, tag, 0, 16);
        Buffer.BlockCopy(pkg, 64, cipher, 0, cipher.Length);

        byte[] pwBytes = Encoding.UTF8.GetBytes(password);
        byte[] key32 = new byte[32];
        IntPtr hPrf = IntPtr.Zero, hAes = IntPtr.Zero, hKey = IntPtr.Zero;
        GCHandle hNonce = default(GCHandle), hAad = default(GCHandle), hTag = default(GCHandle);
        try {
            int st = BCryptOpenAlgorithmProvider(out hPrf, "SHA256", null, BCRYPT_ALG_HANDLE_HMAC_FLAG);
            if (st != 0) throw new InvalidOperationException("OpenSHA256 failed: 0x" + st.ToString("X8"));
            st = BCryptDeriveKeyPBKDF2(hPrf, pwBytes, pwBytes.Length, salt, salt.Length, iterations, key32, key32.Length, 0);
            if (st != 0) throw new InvalidOperationException("PBKDF2 failed: 0x" + st.ToString("X8"));

            st = BCryptOpenAlgorithmProvider(out hAes, "AES", null, 0);
            if (st != 0) throw new InvalidOperationException("OpenAES failed: 0x" + st.ToString("X8"));
            byte[] gcmMode = Encoding.Unicode.GetBytes("ChainingModeGCM\0");
            st = BCryptSetProperty(hAes, "ChainingMode", gcmMode, gcmMode.Length, 0);
            if (st != 0) throw new InvalidOperationException("SetGCM failed: 0x" + st.ToString("X8"));
            st = BCryptGenerateSymmetricKey(hAes, out hKey, IntPtr.Zero, 0, key32, key32.Length, 0);
            if (st != 0) throw new InvalidOperationException("GenKey failed: 0x" + st.ToString("X8"));

            byte[] plain = new byte[cipher.Length];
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

            int cbPlain = 0;
            st = BCryptDecrypt(hKey, cipher, cipher.Length, ref authInfo, null, 0, plain, plain.Length, out cbPlain, 0);
            if (st != 0) {
                throw new UnauthorizedAccessException("Decryption failed: wrong password or corrupted .flash file (NTSTATUS 0x" + st.ToString("X8") + ").");
            }
            if (cbPlain != plain.Length) {
                byte[] trimmed = new byte[cbPlain];
                Buffer.BlockCopy(plain, 0, trimmed, 0, cbPlain);
                return trimmed;
            }
            return plain;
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

$PkgBytes = [System.IO.File]::ReadAllBytes($InputFileFull)
$TarBytes = [K26FlashDecryptCng]::DecryptFlashPackage($PkgBytes, $Password)

$TempTar = Join-Path ([System.IO.Path]::GetTempPath()) ("k26_unpack_" + [Guid]::NewGuid().ToString("N") + ".tar.gz")
try {
    [System.IO.File]::WriteAllBytes($TempTar, $TarBytes)

    # Path traversal safety check before extraction
    $Members = & tar.exe -tzf $TempTar
    if ($LASTEXITCODE -ne 0) { throw "Archive inside .flash is corrupted." }
    foreach ($m in $Members) {
        $norm = ($m -replace '\\', '/').Trim()
        if ($norm.StartsWith("/") -or $norm.Contains("..") -or ($norm.Length -ge 2 -and $norm[1] -eq ":")) {
            throw "Unsafe path inside .flash archive: $m"
        }
    }

    New-Item -ItemType Directory -Force -Path $OutputDirFull | Out-Null
    & tar.exe -xzf $TempTar -C $OutputDirFull
    if ($LASTEXITCODE -ne 0) { throw "Failed extracting .tar.gz payload (exit $LASTEXITCODE)" }

    Write-Host "=== K26 .flash Package Decrypted & Extracted Successfully ==="
    Write-Host "Output Directory: $OutputDirFull"
    Get-ChildItem -Path $OutputDirFull -File | ForEach-Object {
        $md5 = (Get-FileHash -Path $_.FullName -Algorithm MD5).Hash
        $sha = (Get-FileHash -Path $_.FullName -Algorithm SHA256).Hash
        Write-Host ("  {0,-16} {1,10} bytes | MD5: {2} | SHA256: {3}" -f $_.Name, $_.Length, $md5, $sha)
    }
} finally {
    if (Test-Path $TempTar) { Remove-Item -Force $TempTar }
}
