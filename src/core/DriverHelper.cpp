#include "DriverHelper.h"
#include "FtdiProfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <shellapi.h>
#endif

DriverProbeResult DriverHelper::probeFtdiJtagDriver(uint16_t preferredPid)
{
    DriverProbeResult res;
#ifndef Q_OS_WIN
    Q_UNUSED(preferredPid);
    res.state = JtagDriverState::UnsupportedPlatform;
    res.summaryText = QStringLiteral("Windows USB driver check not applicable on this OS.");
    return res;
#else
    HDEVINFO devInfo = SetupDiGetClassDevsW(nullptr, L"USB", nullptr,
                                            DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devInfo == INVALID_HANDLE_VALUE) {
        res.state = JtagDriverState::BoardNotDetected;
        res.summaryText = QStringLiteral("Unable to scan USB devices.");
        return res;
    }

    auto readRegProp = [&](SP_DEVINFO_DATA *data, DWORD prop) -> QString {
        DWORD type = 0;
        DWORD reqSize = 0;
        SetupDiGetDeviceRegistryPropertyW(devInfo, data, prop, &type, nullptr, 0, &reqSize);
        if (reqSize == 0) {
            return {};
        }
        /* +2 bytes guarantees UTF-16 null termination even on non-terminated registry values */
        QByteArray buf(static_cast<int>(reqSize) + 2, '\0');
        if (!SetupDiGetDeviceRegistryPropertyW(devInfo, data, prop, &type,
                                               reinterpret_cast<PBYTE>(buf.data()), reqSize, nullptr)) {
            return {};
        }
        return QString::fromWCharArray(reinterpret_cast<const wchar_t *>(buf.constData()));
    };

    DriverProbeResult bestMatch;
    bool foundAny = false;

    SP_DEVINFO_DATA devData;
    devData.cbSize = sizeof(SP_DEVINFO_DATA);

    for (DWORD i = 0; SetupDiEnumDeviceInfo(devInfo, i, &devData); ++i) {
        wchar_t instBuf[512] = {0};
        if (!SetupDiGetDeviceInstanceIdW(devInfo, &devData, instBuf, 512, nullptr)) {
            continue;
        }
        const QString instId = QString::fromWCharArray(instBuf).toUpper();

        /* Match FTDI FT4232H (6011) or FT2232H (6010) Interface 0 (JTAG Channel A), or FT232H (6014) */
        const bool isFt4232Mi0 = instId.contains(QLatin1String("VID_0403&PID_6011&MI_00"));
        const bool isFt2232Mi0 = instId.contains(QLatin1String("VID_0403&PID_6010&MI_00"));
        const bool isFt232h    = instId.contains(QLatin1String("VID_0403&PID_6014"));
        if (!isFt4232Mi0 && !isFt2232Mi0 && !isFt232h) {
            continue;
        }

        const uint16_t pid = isFt4232Mi0 ? 0x6011U : (isFt2232Mi0 ? 0x6010U : 0x6014U);
        const QString svc = readRegProp(&devData, SPDRP_SERVICE).trimmed();
        QString desc = readRegProp(&devData, SPDRP_FRIENDLYNAME).trimmed();
        if (desc.isEmpty()) {
            desc = readRegProp(&devData, SPDRP_DEVICEDESC).trimmed();
        }

        DriverProbeResult candidate;
        candidate.vid = 0x0403U;
        candidate.pid = pid;
        candidate.instanceId = instId;
        candidate.deviceDescription = desc.isEmpty() ? QStringLiteral("FTDI JTAG Interface 0") : desc;
        candidate.currentService = svc.isEmpty() ? QStringLiteral("none") : svc;

        const QString svcUpper = svc.toUpper();
        if (svcUpper == QLatin1String("WINUSB") || svcUpper == QLatin1String("LIBUSBK")) {
            candidate.state = JtagDriverState::ReadyWinUsb;
            candidate.summaryText = QStringLiteral("JTAG Ready (%1)").arg(candidate.deviceDescription);
        } else {
            candidate.state = JtagDriverState::NeedsWinUsbDriver;
            candidate.summaryText = QStringLiteral("JTAG IC driver not installed (%1 is using '%2' instead of WinUSB)")
                                        .arg(candidate.deviceDescription, candidate.currentService);
        }

        /* Prefer ReadyWinUsb over NeedsWinUsb, and match preferredPid when specified */
        const bool betterState = !foundAny ||
                                 (candidate.state == JtagDriverState::ReadyWinUsb &&
                                  bestMatch.state != JtagDriverState::ReadyWinUsb);
        const bool exactPid = (preferredPid != 0 && pid == preferredPid);
        if (betterState || exactPid) {
            bestMatch = candidate;
            foundAny = true;
            if (exactPid && candidate.state == JtagDriverState::ReadyWinUsb) {
                break;
            }
        }
    }

    SetupDiDestroyDeviceInfoList(devInfo);

    if (foundAny) {
        return bestMatch;
    }

    res.state = JtagDriverState::BoardNotDetected;
    res.summaryText = QStringLiteral("JTAG port not detected — connect K26 board or install JTAG IC driver");
    return res;
#endif
}

uint16_t DriverHelper::normalizeSupportedFtdiPid(uint16_t detectedPid)
{
    if (detectedPid == 0x6010U) {
        return 0x6010U; /* FT2232H */
    }
    return 0x6011U;     /* FT4232H (Kria KV260/KR260 default) */
}

QStringList DriverHelper::buildWdiSimpleArgs(uint16_t pid,
                                             const QString &destDir,
                                             const QString &deviceName)
{
    const uint16_t safePid = normalizeSupportedFtdiPid(pid);
    const QString pidHex = QStringLiteral("0x") +
                           QString::number(safePid, 16).rightJustified(4, QLatin1Char('0')).toLower();
    const QString resolvedName = deviceName.trimmed().isEmpty()
        ? (safePid == 0x6010U
               ? QStringLiteral("K26 JTAG (FT2232H Interface 0)")
               : QStringLiteral("K26 JTAG (FT4232H Interface 0)"))
        : deviceName.trimmed();

    /* Strictly lock WinUSB (type 0) to FTDI VID 0x0403, PID 6011/6010, Interface 0 (--iid 0).
     * Never touches Interface 1/2/3 (UART COM ports). */
    QStringList args;
    args << QStringLiteral("--type") << QStringLiteral("0")
         << QStringLiteral("--vid") << QStringLiteral("0x0403")
         << QStringLiteral("--pid") << pidHex
         << QStringLiteral("--iid") << QStringLiteral("0")
         << QStringLiteral("--name") << resolvedName
         << QStringLiteral("--inf") << QStringLiteral("k26_jtag_winusb.inf")
         << QStringLiteral("--dest") << QDir::toNativeSeparators(destDir)
         << QStringLiteral("--progressbar")
         << QStringLiteral("--timeout") << QStringLiteral("60000");
    return args;
}

static QString quoteWinArg(const QString &arg)
{
    if (!arg.contains(QLatin1Char(' ')) && !arg.contains(QLatin1Char('\t')) && !arg.contains(QLatin1Char('"'))) {
        return arg;
    }
    QString escaped = arg;
    escaped.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

static QString describeWdiExitCode(int32_t code)
{
    switch (code) {
    case 0:   return QStringLiteral("Success");
    case -1:  return QStringLiteral("I/O error while preparing or installing driver files");
    case -2:  return QStringLiteral("Invalid driver installation parameter");
    case -3:  return QStringLiteral("Administrator permission denied");
    case -4:  return QStringLiteral("Matching FTDI Interface 0 device not found");
    case -5:  return QStringLiteral("Required driver resource not found");
    case -6:  return QStringLiteral("Another Windows driver installation is already in progress");
    case -7:  return QStringLiteral("Driver installation timed out");
    case -9:  return QStringLiteral("Driver installation was cancelled by user");
    case -11: return QStringLiteral("Operation not supported on this Windows version");
    default:  return QStringLiteral("libwdi error code %1").arg(code);
    }
}

bool DriverHelper::installWinUsbInterface0Elevated(uint16_t pid, QString *outMessage)
{
    const QString wdiPath = AppPaths::wdiSimpleExecutable();
    if (!QFileInfo::exists(wdiPath)) {
        if (outMessage) {
            *outMessage = QStringLiteral("1-click driver installer (wdi-simple.exe) not found at: %1").arg(wdiPath);
        }
        return false;
    }

#ifdef Q_OS_WIN
    const uint16_t safePid = normalizeSupportedFtdiPid(pid);
    const QString pidHexUpper = QString::number(safePid, 16).rightJustified(4, QLatin1Char('0')).toUpper();
    const QString destDir = QDir::cleanPath(QDir::tempPath() + QStringLiteral("/k26_wdi_driver"));
    QDir().mkpath(destDir);

    const QStringList args = buildWdiSimpleArgs(safePid, destDir);
    QStringList quoted;
    quoted.reserve(args.size());
    for (const QString &a : args) {
        quoted << quoteWinArg(a);
    }
    const QString params = quoted.join(QLatin1Char(' '));
    const QString nativeExe = QDir::toNativeSeparators(wdiPath);
    const QString nativeDir = QDir::toNativeSeparators(QFileInfo(wdiPath).absolutePath());

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = reinterpret_cast<const wchar_t *>(nativeExe.utf16());
    sei.lpParameters = reinterpret_cast<const wchar_t *>(params.utf16());
    sei.lpDirectory = reinterpret_cast<const wchar_t *>(nativeDir.utf16());
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        const DWORD lastErr = GetLastError();
        if (outMessage) {
            if (lastErr == ERROR_CANCELLED) {
                *outMessage = QStringLiteral("Administrator UAC prompt was cancelled.");
            } else {
                *outMessage = QStringLiteral("Failed to launch wdi-simple.exe (Windows error %1).").arg(lastErr);
            }
        }
        return false;
    }

    if (sei.hProcess != nullptr) {
        constexpr DWORD kWaitSliceMs = 50;
        constexpr DWORD kMaxWaitMs = 95000;
        DWORD waited = 0;
        DWORD waitRes = WAIT_TIMEOUT;
        while (waited < kMaxWaitMs) {
            waitRes = WaitForSingleObject(sei.hProcess, kWaitSliceMs);
            if (waitRes != WAIT_TIMEOUT) {
                break;
            }
            waited += kWaitSliceMs;
            if (QCoreApplication::instance()) {
                QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 30);
            }
        }

        if (waitRes == WAIT_TIMEOUT) {
            CloseHandle(sei.hProcess);
            if (outMessage) {
                *outMessage = QStringLiteral("Timed out waiting for WinUSB driver installation to finish.");
            }
            return false;
        }

        DWORD rawExit = 1;
        GetExitCodeProcess(sei.hProcess, &rawExit);
        CloseHandle(sei.hProcess);

        const int32_t exitCode = static_cast<int32_t>(rawExit);
        if (exitCode != 0) {
            if (outMessage) {
                *outMessage = QStringLiteral("1-click WinUSB driver installation failed: %1.")
                                  .arg(describeWdiExitCode(exitCode));
            }
            return false;
        }
    }

    if (outMessage) {
        *outMessage = QStringLiteral(
            "WinUSB driver installed successfully for FTDI Interface 0 (VID:0403 PID:%1 MI_00).\n"
            "UART COM ports (Interface 1/2/3) were not modified.").arg(pidHexUpper);
    }
    return true;
#else
    Q_UNUSED(pid);
    if (outMessage) {
        *outMessage = QStringLiteral("1-click WinUSB driver installer is Windows-only.");
    }
    return false;
#endif
}

bool DriverHelper::ensureZadigConfig(const QString &zadigExePath, QString *outError)
{
    QFileInfo fi(zadigExePath);
    const QString iniPath = fi.dir().filePath(QStringLiteral("zadig.ini"));
    if (QFileInfo::exists(iniPath)) {
        return true;
    }
    QFile file(iniPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (outError) {
            *outError = QStringLiteral("Could not write zadig.ini: %1").arg(file.errorString());
        }
        return false;
    }
    QTextStream ts(&file);
    ts << "[general]\n"
       << "advanced_mode = false\n"
       << "exit_on_success = false\n"
       << "log_level = 0\n\n"
       << "[device]\n"
       << "list_all = true\n"
       << "include_hubs = false\n"
       << "trim_whitespaces = true\n\n"
       << "[driver]\n"
       << "default_driver = 0\n"
       << "extract_only = false\n";
    return true;
}

bool DriverHelper::launchZadigElevated(QString *outError)
{
    const QString zadigPath = AppPaths::zadigExecutable();
    if (!QFileInfo::exists(zadigPath)) {
        if (outError) {
            *outError = QStringLiteral("Driver installer tool (zadig.exe) not found at: %1").arg(zadigPath);
        }
        return false;
    }

    /* Best effort: ensure zadig.ini exists next to zadig.exe */
    ensureZadigConfig(zadigPath, nullptr);

#ifdef Q_OS_WIN
    const QString nativeExe = QDir::toNativeSeparators(zadigPath);
    const QString nativeDir = QDir::toNativeSeparators(QFileInfo(zadigPath).absolutePath());
    HINSTANCE hRes = ShellExecuteW(
        nullptr,
        L"runas",
        reinterpret_cast<const wchar_t *>(nativeExe.utf16()),
        nullptr,
        reinterpret_cast<const wchar_t *>(nativeDir.utf16()),
        SW_SHOWNORMAL
    );
    if (reinterpret_cast<intptr_t>(hRes) <= 32) {
        if (outError) {
            *outError = QStringLiteral("Failed to launch JTAG Driver Installer (UAC cancelled or error %1).")
                            .arg(reinterpret_cast<intptr_t>(hRes));
        }
        return false;
    }
    return true;
#else
    if (outError) {
        *outError = QStringLiteral("Driver installer is Windows-only.");
    }
    return false;
#endif
}
