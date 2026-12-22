#include <QtTest>
#include <QByteArray>
#include <QVector>
#include <deque>
#include <cstdint>
#include <cstring>

#include "gqspi.h"
#include "qspi_nor.h"
#include "crc32.h"
#include "mailbox.h"
#include "core/FirmwareValidator.h"

namespace {

/*
 * Realistic ZynqMP GQSPI Hardware Controller + Micron MT25QU512 SPI NOR Simulator.
 * Enforces real hardware FIFO depths (63 words), threshold-based TXNOTFULL vs true TXFULL,
 * CS assert/deassert transaction boundaries, 4-byte opcodes (0xDC/0x12/0x0C), and Micron FSR (0x70).
 */
struct MockGqspiHardware {
    static constexpr uint32_t kLqspiEn    = 0xFF0F0014U;
    static constexpr uint32_t kBase       = 0xFF0F0100U;
    static constexpr uint32_t kCfg        = kBase + 0x00U;
    static constexpr uint32_t kIsr        = kBase + 0x04U;
    static constexpr uint32_t kEn         = kBase + 0x14U;
    static constexpr uint32_t kTxd        = kBase + 0x1CU;
    static constexpr uint32_t kRxd        = kBase + 0x20U;
    static constexpr uint32_t kTxThresh   = kBase + 0x28U;
    static constexpr uint32_t kGenFifo    = kBase + 0x40U;
    static constexpr uint32_t kSel        = kBase + 0x44U;
    static constexpr uint32_t kFifoCtrl   = kBase + 0x4CU;

    uint32_t lqspiEn = 1U;
    uint32_t cfg = 0U;
    uint32_t en = 0U;
    uint32_t sel = 0U;
    uint32_t txThresh = 1U;
    std::deque<uint32_t> txFifo;
    std::deque<uint32_t> rxFifo;
    std::deque<uint32_t> genFifo;

    /* Simulated Micron MT25QU512 NOR Flash (mapped window of 256 KB at offset 0 and high 4-byte offset 0x01000000) */
    bool csAsserted = false;
    bool writeEnabled = false;
    bool softResetSeen = false;
    bool rstenSeen = false;
    uint8_t jedec[3] = {0x20, 0xBB, 0x20}; /* Micron MT25QU512 (64 MB) */
    uint8_t statusReg = 0x00U;
    bool hwWriteProtect = false;
    int wrsrCount = 0;
    uint8_t fsrInjectError = 0x00U;
    QByteArray curTxBytes;
    QByteArray flashLow;    /* 0x00000000 .. 0x0003FFFF (256 KB) */
    QByteArray flashImgA;   /* 0x00200000 .. 0x0023FFFF (256 KB — KV260 Image A offset 0x200000!) */
    QByteArray flashHigh;   /* 0x01000000 .. 0x0103FFFF (256 KB — proves 4-byte addressing!) */

    void reset()
    {
        lqspiEn = 1U; cfg = 0U; en = 0U; sel = 0U; txThresh = 1U;
        txFifo.clear(); rxFifo.clear(); genFifo.clear();
        csAsserted = false; writeEnabled = false; softResetSeen = false; rstenSeen = false;
        jedec[0] = 0x20; jedec[1] = 0xBB; jedec[2] = 0x20;
        statusReg = 0x00U;
        hwWriteProtect = false;
        wrsrCount = 0;
        fsrInjectError = 0x00U;
        curTxBytes.clear();
        flashLow = QByteArray(256 * 1024, '\xFF');
        flashImgA = QByteArray(256 * 1024, '\xFF');
        flashHigh = QByteArray(256 * 1024, '\xFF');
    }

    QByteArray *resolveFlashRegion(uint32_t addr, uint32_t &localOff)
    {
        if (addr < static_cast<uint32_t>(flashLow.size())) {
            localOff = addr;
            return &flashLow;
        }
        if (addr >= 0x00200000U && addr < 0x00200000U + static_cast<uint32_t>(flashImgA.size())) {
            localOff = addr - 0x00200000U;
            return &flashImgA;
        }
        if (addr >= 0x01000000U && addr < 0x01000000U + static_cast<uint32_t>(flashHigh.size())) {
            localOff = addr - 0x01000000U;
            return &flashHigh;
        }
        return nullptr;
    }

    uint32_t computeIsr() const
    {
        uint32_t isr = 0U;
        if (txFifo.size() < txThresh) isr |= 0x00000004U; /* TXNOTFULL (threshold-based!) */
        if (txFifo.size() >= 63U)     isr |= 0x00000008U; /* TXFULL */
        if (!rxFifo.empty())          isr |= 0x00000010U; /* RXNEMPTY */
        if (genFifo.empty())          isr |= 0x00000080U; /* GENFIFOEMPTY */
        if (txFifo.empty())           isr |= 0x00000100U; /* TXEMPTY */
        if (genFifo.size() >= 32U)    isr |= 0x00000400U; /* GENFIFOFULL */
        return isr;
    }

    void processTxOnCsDeassert()
    {
        if (curTxBytes.isEmpty()) return;
        const uint8_t op = static_cast<uint8_t>(curTxBytes[0]);
        if (op == 0x66U) {
            rstenSeen = true;
        } else if (op == 0x99U && rstenSeen) {
            softResetSeen = true;
            rstenSeen = false;
            writeEnabled = false;
        } else if (op == 0x06U) {
            writeEnabled = true;
        } else if (op == 0x01U && curTxBytes.size() == 2 && writeEnabled) {
            ++wrsrCount;
            if (!hwWriteProtect) {
                statusReg = static_cast<uint8_t>(curTxBytes[1]) & 0x7CU;
            }
            writeEnabled = false;
        } else if (op == 0x50U) {
            fsrInjectError = 0x00U;
        } else if (op == 0xDCU && curTxBytes.size() == 5 && writeEnabled) {
            if ((statusReg & 0x7CU) != 0U) {
                fsrInjectError |= 0x22U; /* Micron FSR: Erase error + Protection error */
                writeEnabled = false;
            } else {
                const uint32_t addr = (static_cast<uint8_t>(curTxBytes[1]) << 24) |
                                      (static_cast<uint8_t>(curTxBytes[2]) << 16) |
                                      (static_cast<uint8_t>(curTxBytes[3]) << 8)  |
                                       static_cast<uint8_t>(curTxBytes[4]);
                uint32_t localOff = 0;
                if (QByteArray *reg = resolveFlashRegion(addr, localOff)) {
                    const uint32_t secBase = localOff & ~0xFFFFU;
                    for (uint32_t i = 0; i < 65536U && (secBase + i) < static_cast<uint32_t>(reg->size()); ++i) {
                        (*reg)[static_cast<int>(secBase + i)] = '\xFF';
                    }
                }
                writeEnabled = false;
            }
        } else if (op == 0x12U && curTxBytes.size() > 5 && writeEnabled) {
            if ((statusReg & 0x7CU) != 0U) {
                fsrInjectError |= 0x12U; /* Micron FSR: Program error + Protection error */
                writeEnabled = false;
            } else {
                const uint32_t addr = (static_cast<uint8_t>(curTxBytes[1]) << 24) |
                                      (static_cast<uint8_t>(curTxBytes[2]) << 16) |
                                      (static_cast<uint8_t>(curTxBytes[3]) << 8)  |
                                       static_cast<uint8_t>(curTxBytes[4]);
                uint32_t localOff = 0;
                if (QByteArray *reg = resolveFlashRegion(addr, localOff)) {
                    for (int i = 5; i < curTxBytes.size(); ++i) {
                        const int idx = static_cast<int>(localOff) + (i - 5);
                        if (idx < reg->size()) {
                            /* NOR flash programming clears bits (AND operation) */
                            (*reg)[idx] = static_cast<char>(static_cast<uint8_t>((*reg)[idx]) & static_cast<uint8_t>(curTxBytes[i]));
                        }
                    }
                }
                writeEnabled = false;
            }
        }
        curTxBytes.clear();
    }

    QByteArray computeRxBytes(size_t rxLen)
    {
        QByteArray out(static_cast<int>(rxLen), '\xFF');
        if (curTxBytes.isEmpty()) return out;
        const uint8_t op = static_cast<uint8_t>(curTxBytes[0]);
        if (op == 0x9FU && rxLen >= 3) {
            out[0] = static_cast<char>(jedec[0]);
            out[1] = static_cast<char>(jedec[1]);
            out[2] = static_cast<char>(jedec[2]);
        } else if (op == 0x05U && rxLen >= 1) {
            out[0] = static_cast<char>(statusReg); /* WIP = 0, plus current BP bits */
        } else if (op == 0x70U && rxLen >= 1) {
            out[0] = static_cast<char>(0x80U | fsrInjectError); /* Ready | optional error */
        } else if (op == 0x0CU && curTxBytes.size() == 6) {
            const uint32_t addr = (static_cast<uint8_t>(curTxBytes[1]) << 24) |
                                  (static_cast<uint8_t>(curTxBytes[2]) << 16) |
                                  (static_cast<uint8_t>(curTxBytes[3]) << 8)  |
                                   static_cast<uint8_t>(curTxBytes[4]);
            uint32_t localOff = 0;
            if (QByteArray *reg = resolveFlashRegion(addr, localOff)) {
                for (size_t i = 0; i < rxLen; ++i) {
                    if (localOff + i < static_cast<uint32_t>(reg->size())) {
                        out[static_cast<int>(i)] = (*reg)[static_cast<int>(localOff + i)];
                    }
                }
            }
            /* Advance address so multi-chunk gqspi_rx works identically to real SPI flash! */
            const uint32_t nextAddr = addr + static_cast<uint32_t>(rxLen);
            curTxBytes[1] = static_cast<char>((nextAddr >> 24) & 0xFFU);
            curTxBytes[2] = static_cast<char>((nextAddr >> 16) & 0xFFU);
            curTxBytes[3] = static_cast<char>((nextAddr >> 8)  & 0xFFU);
            curTxBytes[4] = static_cast<char>(nextAddr & 0xFFU);
        }
        return out;
    }

    void executeGenFifo()
    {
        while (!genFifo.empty()) {
            const uint32_t e = genFifo.front();
            genFifo.pop_front();

            const bool csLow    = (e & 0x00001000U) != 0U;
            const bool dataXfer = (e & 0x00000100U) != 0U;
            const bool isTx     = (e & 0x00010000U) != 0U;
            const bool isRx     = (e & 0x00020000U) != 0U;
            const uint32_t imm  = e & 0xFFU;

            if (!dataXfer) {
                if (csLow) {
                    csAsserted = true;
                    curTxBytes.clear();
                } else {
                    processTxOnCsDeassert();
                    csAsserted = false;
                }
            } else if (isTx && csAsserted) {
                const size_t words = (imm + 3U) / 4U;
                for (size_t w = 0; w < words; ++w) {
                    const uint32_t word = txFifo.empty() ? 0U : txFifo.front();
                    if (!txFifo.empty()) txFifo.pop_front();
                    for (size_t b = 0; b < 4U && (w * 4U + b) < imm; ++b) {
                        curTxBytes.append(static_cast<char>((word >> (b * 8U)) & 0xFFU));
                    }
                }
            } else if (isRx && csAsserted) {
                const QByteArray rx = computeRxBytes(imm);
                const size_t words = (imm + 3U) / 4U;
                for (size_t w = 0; w < words; ++w) {
                    uint32_t word = 0U;
                    for (size_t b = 0; b < 4U && (w * 4U + b) < imm; ++b) {
                        word |= static_cast<uint32_t>(static_cast<uint8_t>(rx[static_cast<int>(w * 4U + b)])) << (b * 8U);
                    }
                    rxFifo.push_back(word);
                }
            }
        }
    }

    void write32(uint32_t addr, uint32_t val)
    {
        if (addr == kLqspiEn) { lqspiEn = val; return; }
        if (addr == kCfg) {
            cfg = val & ~0x10000000U;
            if (val & 0x10000000U) { /* START_GEN_FIFO */
                executeGenFifo();
            }
            return;
        }
        if (addr == kEn) { en = val; return; }
        if (addr == kSel) { sel = val; return; }
        if (addr == kTxThresh) { txThresh = val; return; }
        if (addr == kFifoCtrl) {
            if (val & 1U) genFifo.clear();
            if (val & 2U) txFifo.clear();
            if (val & 4U) rxFifo.clear();
            return;
        }
        if (addr == kTxd) {
            if (txFifo.size() < 63U) txFifo.push_back(val);
            return;
        }
        if (addr == kGenFifo) {
            genFifo.push_back(val);
            return;
        }
    }

    uint32_t read32(uint32_t addr)
    {
        if (addr == kCfg) return cfg;
        if (addr == kIsr) return computeIsr();
        if (addr == kRxd) {
            if (rxFifo.empty()) return 0U;
            uint32_t v = rxFifo.front();
            rxFifo.pop_front();
            return v;
        }
        return 0U;
    }
};

MockGqspiHardware g_hw;

void hostWrite(uint32_t addr, uint32_t val) { g_hw.write32(addr, val); }
uint32_t hostRead(uint32_t addr) { return g_hw.read32(addr); }

} // namespace

class TestTargetFlasherC : public QObject {
    Q_OBJECT
private slots:
    void init()
    {
        g_hw.reset();
        gqspi_set_host_mmio(&hostWrite, &hostRead);
    }

    void testCrc32MatchesHostImplementation()
    {
        const QByteArray vec("123456789");
        QCOMPARE(k26_crc32_compute(reinterpret_cast<const uint8_t *>(vec.constData()), vec.size()), 0xCBF43926U);

        QByteArray big(65536, '\0');
        for (int i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 73 + 19) & 0xFF);
        QCOMPARE(k26_crc32_compute(reinterpret_cast<const uint8_t *>(big.constData()), big.size()),
                 FirmwareValidator::computeCrc32(big));
    }

    void testGqspiInitAndMicronProbe()
    {
        QCOMPARE(gqspi_init(), 0);
        QCOMPARE(g_hw.lqspiEn, 0U);
        QCOMPARE(g_hw.sel, 1U);
        QCOMPARE(g_hw.en, 1U);
        QCOMPARE(g_hw.txThresh, 32U);

        QspiFlashInfo info{};
        QCOMPARE(qspi_nor_probe(&info), 0);
        QVERIFY(g_hw.softResetSeen);
        QCOMPARE(info.jedec_id, 0x0020BB20U);
        QCOMPARE(info.size_bytes, 64U * 1024U * 1024U);
        QCOMPARE(info.is_micron, static_cast<uint8_t>(1));

        /* Dead bus (all 0xFF or all 0x00) must be rejected */
        g_hw.jedec[0] = 0xFF; g_hw.jedec[1] = 0xFF; g_hw.jedec[2] = 0xFF;
        QCOMPARE(qspi_nor_probe(&info), static_cast<int>(K26_ERR_BAD_JEDEC));
    }

    void testEraseProgramRead4ByteLowAndHighAddresses()
    {
        QCOMPARE(gqspi_init(), 0);
        QspiFlashInfo info{};
        QCOMPARE(qspi_nor_probe(&info), 0);

        /* Pre-dirty sector at 0x0, KV260 Image A offset 0x00200000, and high 4-byte offset 0x01000000 */
        g_hw.flashLow.fill('\x5A', 65536);
        g_hw.flashImgA.fill('\x00', 65536);
        g_hw.flashHigh.fill('\x00', 65536);

        QCOMPARE(qspi_nor_erase_64k(&info, 0x00200000U), 0);
        QCOMPARE(qspi_nor_erase_64k(&info, 0x01000000U), 0);
        /* Verify 0x00000000 (KV260 Image Selector) was NOT modified by erasing 0x00200000 */
        QCOMPARE(static_cast<uint8_t>(g_hw.flashLow[0]), static_cast<uint8_t>(0x5A));

        /* Program 256-byte full pages (exercises multi-chunk 128B+128B TX FIFO transfer!) */
        uint8_t page[256];
        for (int i = 0; i < 256; ++i) page[i] = static_cast<uint8_t>((i * 5 + 3) & 0xFF);

        QCOMPARE(qspi_nor_program_page(&info, 0x00200000U, page, 256), 0);
        QCOMPARE(qspi_nor_program_page(&info, 0x01000100U, page, 256), 0);

        /* Reject page boundary wraparound */
        QCOMPARE(qspi_nor_program_page(&info, 0x00200080U, page, 200), static_cast<int>(K26_ERR_OUT_OF_RANGE));

        /* Read back 256 bytes from 0x00200000 and 0x01000100 and compare byte-for-byte */
        uint8_t rdImgA[256] = {0};
        uint8_t rdHigh[256] = {0};
        QCOMPARE(qspi_nor_read(0x00200000U, rdImgA, 256), 0);
        QCOMPARE(qspi_nor_read(0x01000100U, rdHigh, 256), 0);
        QCOMPARE(std::memcmp(rdImgA, page, 256), 0);
        QCOMPARE(std::memcmp(rdHigh, page, 256), 0);
        QCOMPARE(static_cast<uint8_t>(g_hw.flashLow[0]), static_cast<uint8_t>(0x5A));
    }

    void testMicronFsrErrorDetection()
    {
        QCOMPARE(gqspi_init(), 0);
        QspiFlashInfo info{};
        QCOMPARE(qspi_nor_probe(&info), 0);

        /* Inject Micron FSR erase error (bit 5 = 0x20) */
        g_hw.fsrInjectError = 0x20U;
        QCOMPARE(qspi_nor_erase_64k(&info, 0x00000000U), static_cast<int>(K26_ERR_ERASE_FSR_FAIL));

        /* Inject Micron FSR program error (bit 4 = 0x10) */
        uint8_t buf[16] = {1, 2, 3, 4};
        g_hw.fsrInjectError = 0x10U;
        QCOMPARE(qspi_nor_program_page(&info, 0x00000000U, buf, 16), static_cast<int>(K26_ERR_PROG_FSR_FAIL));
    }

    void testBlockProtectionAutoUnlockAndHardwareLock()
    {
        QCOMPARE(gqspi_init(), 0);

        /* 1. Flash powers up with Block Protection bits active (BP0..BP3 + TB = 0x7C) */
        g_hw.statusReg = 0x7CU;
        QspiFlashInfo info{};
        QCOMPARE(qspi_nor_probe(&info), 0);
        QCOMPARE(g_hw.wrsrCount, 1);
        QCOMPARE(g_hw.statusReg, static_cast<uint8_t>(0x00U));

        /* Erase & program must now succeed cleanly */
        g_hw.flashLow.fill('\x00', 65536);
        QCOMPARE(qspi_nor_erase_64k(&info, 0x00000000U), 0);
        uint8_t pattern[32];
        for (int i = 0; i < 32; ++i) pattern[i] = static_cast<uint8_t>(0xA0 + i);
        QCOMPARE(qspi_nor_program_page(&info, 0x00000000U, pattern, 32), 0);
        uint8_t readback[32] = {0};
        QCOMPARE(qspi_nor_read(0x00000000U, readback, 32), 0);
        QCOMPARE(std::memcmp(readback, pattern, 32), 0);

        /* 2. Explicit unlock before erase when BP bits are non-zero (0x3C) */
        g_hw.statusReg = 0x3CU;
        QCOMPARE(qspi_nor_unlock_bp(&info), 0);
        QCOMPARE(g_hw.wrsrCount, 2);
        QCOMPARE(g_hw.statusReg, static_cast<uint8_t>(0x00U));

        /* 3. When BP bits are already clear, unlock is a fast no-op (no unnecessary WRSR) */
        QCOMPARE(qspi_nor_unlock_bp(&info), 0);
        QCOMPARE(g_hw.wrsrCount, 2);

        /* 4. Hardware-locked flash (WP# held low so WRSR cannot clear BP bits) returns K26_ERR_BP_UNLOCK_FAIL */
        g_hw.statusReg = 0x7CU;
        g_hw.hwWriteProtect = true;
        QCOMPARE(qspi_nor_unlock_bp(&info), static_cast<int>(K26_ERR_BP_UNLOCK_FAIL));
    }
};

QTEST_MAIN(TestTargetFlasherC)
#include "test_target_flasher_c.moc"
