#include <QtTest>
#include <QByteArray>
#include <QVector>
#include <deque>
#include <cstdint>
#include <cstring>

#include "gqspi.h"
#include "qspi_nor.h"
#include "sdhci.h"
#include "emmc.h"
#include "crc32.h"
#include "mailbox.h"
#include "mailbox_emmc.h"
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

/*
 * Realistic ZynqMP SD0 (Arasan SDHCI 3.0) + JEDEC eMMC 5.1 Simulator.
 * Emulates 16 GB eMMC (SEC_COUNT = 30,777,344), 1.8V bus power, 10-bit clock divider,
 * 8-bit bus switch, EXT_CSD[179] PARTITION_CONFIG, CSD/USER_WP write-protect,
 * multi-block PIO CMD25/CMD18, single-block CMD24/CMD17, and CMD35/36/38 erase.
 */
struct MockSdhciEmmcHardware {
    static constexpr uint32_t kTotalSectors = 30777344U; /* ~14.7 GiB / 16 GB K26 SOM eMMC */
    static constexpr uint32_t kStorageWindowSectors = 4096U; /* Backing store for LBA 0..4095 */

    uint16_t blkSize = 0U;
    uint16_t blkCnt = 0U;
    uint32_t arg = 0U;
    uint16_t xferMode = 0U;
    uint32_t resp[4] = {0U, 0U, 0U, 0U};
    uint8_t  hostCtrl1 = 0U;
    uint8_t  pwrCtrl = 0U;
    uint16_t clkCtrl = 0U;
    uint8_t  timeoutCtrl = 0U;
    uint8_t  swRst = 0U;
    uint16_t normIntrSts = 0U;
    uint16_t errIntrSts = 0U;
    uint16_t normIntrStsEn = 0U;
    uint16_t errIntrStsEn = 0U;
    uint32_t capsLo = (200U << 8); /* 200 MHz SD0 base clock */

    int ocrPollsLeft = 2;
    uint8_t extCsd[512] = {0};
    bool csdWriteProtected = false;
    bool lockPartCfg = false;
    bool injectCmdTimeout = false;
    uint32_t eraseStartLba = 0U;
    uint32_t eraseEndLba = 0U;
    int eraseCmd38Count = 0;
    int cmd25Count = 0;
    int cmd18Count = 0;

    QByteArray storage; /* kStorageWindowSectors * 512 */
    std::deque<uint32_t> pioReadWords;
    std::vector<uint32_t> pioWriteWords;
    uint32_t pendingWriteLba = 0U;
    uint32_t pendingWriteBlocks = 0U;

    void reset()
    {
        blkSize = 0U; blkCnt = 0U; arg = 0U; xferMode = 0U;
        std::memset(resp, 0, sizeof(resp));
        hostCtrl1 = 0U; pwrCtrl = 0U; clkCtrl = 0U; timeoutCtrl = 0U; swRst = 0U;
        normIntrSts = 0U; errIntrSts = 0U; normIntrStsEn = 0U; errIntrStsEn = 0U;
        capsLo = (200U << 8);
        ocrPollsLeft = 2;
        std::memset(extCsd, 0, sizeof(extCsd));
        extCsd[192] = 8U; /* EXT_CSD rev 1.8 (eMMC 5.1) */
        extCsd[212] = static_cast<uint8_t>(kTotalSectors & 0xFFU);
        extCsd[213] = static_cast<uint8_t>((kTotalSectors >> 8) & 0xFFU);
        extCsd[214] = static_cast<uint8_t>((kTotalSectors >> 16) & 0xFFU);
        extCsd[215] = static_cast<uint8_t>((kTotalSectors >> 24) & 0xFFU);
        csdWriteProtected = false;
        lockPartCfg = false;
        injectCmdTimeout = false;
        eraseStartLba = 0U; eraseEndLba = 0U;
        eraseCmd38Count = 0; cmd25Count = 0; cmd18Count = 0;
        storage = QByteArray(static_cast<int>(kStorageWindowSectors * 512U), '\x00');
        pioReadWords.clear();
        pioWriteWords.clear();
        pendingWriteLba = 0U;
        pendingWriteBlocks = 0U;
    }

    void queueReadBytes(const uint8_t *src, size_t len)
    {
        pioReadWords.clear();
        for (size_t i = 0; i + 3 < len; i += 4) {
            uint32_t w = static_cast<uint32_t>(src[i]) |
                         (static_cast<uint32_t>(src[i + 1]) << 8) |
                         (static_cast<uint32_t>(src[i + 2]) << 16) |
                         (static_cast<uint32_t>(src[i + 3]) << 24);
            pioReadWords.push_back(w);
        }
        normIntrSts |= SDHCI_INT_BUF_RD_RDY;
    }

    void executeCmd(uint16_t cmdReg)
    {
        const uint8_t idx = static_cast<uint8_t>((cmdReg >> 8) & 0x3FU);
        std::memset(resp, 0, sizeof(resp));

        if (injectCmdTimeout) {
            errIntrSts |= SDHCI_ERR_CMD_TIMEOUT;
            normIntrSts |= SDHCI_INT_ERR_SUMMARY;
            return;
        }

        normIntrSts |= SDHCI_INT_CMD_COMPLETE;
        switch (idx) {
        case 0:
            break;
        case 1:
            if (ocrPollsLeft > 0) {
                --ocrPollsLeft;
                resp[0] = 0x40FF8080U; /* busy=0 */
            } else {
                resp[0] = 0xC0FF8080U; /* ready=1, sector mode */
            }
            break;
        case 2:
            /* MID=0x13 (Micron), PNM="S0J9K8" in SDHCI R2 format (shifted right by 8 bits) */
            resp[3] = (0x13U << 16) | 0x014EU;
            resp[2] = (static_cast<uint32_t>('S') << 24) |
                      (static_cast<uint32_t>('0') << 16) |
                      (static_cast<uint32_t>('J') << 8) |
                      static_cast<uint32_t>('9');
            resp[1] = (static_cast<uint32_t>('K') << 24) | (static_cast<uint32_t>('8') << 16);
            resp[0] = 0x12345678U;
            break;
        case 3:
        case 7:
        case 16:
            resp[0] = (4U << 9) | (1U << 8); /* TRAN + READY_FOR_DATA */
            if (idx == 7) normIntrSts |= SDHCI_INT_XFER_COMPLETE;
            break;
        case 6: {
            const uint8_t extIdx = static_cast<uint8_t>((arg >> 16) & 0xFFU);
            const uint8_t extVal = static_cast<uint8_t>((arg >> 8) & 0xFFU);
            if (extIdx == 179U && !lockPartCfg) {
                extCsd[179] = extVal;
            } else if (extIdx == 183U) {
                extCsd[183] = extVal;
            }
            resp[0] = (4U << 9) | (1U << 8);
            normIntrSts |= SDHCI_INT_XFER_COMPLETE;
            break;
        }
        case 8:
            resp[0] = (4U << 9) | (1U << 8);
            queueReadBytes(extCsd, 512U);
            break;
        case 9:
            resp[0] = csdWriteProtected ? (1U << 5) : 0U; /* PERM_WRITE_PROTECT at CSD bit 13 -> resp[0] bit 5 */
            break;
        case 13:
            resp[0] = (4U << 9) | (1U << 8); /* TRAN + READY_FOR_DATA */
            break;
        case 17:
        case 18: {
            if (idx == 18) ++cmd18Count;
            resp[0] = (4U << 9) | (1U << 8);
            const uint32_t startLba = arg;
            const uint32_t nBlks = (idx == 18) ? blkCnt : 1U;
            QByteArray tmp(static_cast<int>(nBlks * 512U), '\x00');
            for (uint32_t b = 0; b < nBlks; ++b) {
                if (startLba + b < kStorageWindowSectors) {
                    std::memcpy(tmp.data() + (b * 512U), storage.constData() + ((startLba + b) * 512U), 512U);
                }
            }
            queueReadBytes(reinterpret_cast<const uint8_t *>(tmp.constData()), static_cast<size_t>(tmp.size()));
            break;
        }
        case 24:
        case 25:
            if (idx == 25) ++cmd25Count;
            resp[0] = (4U << 9) | (1U << 8);
            pendingWriteLba = arg;
            pendingWriteBlocks = (idx == 25) ? blkCnt : 1U;
            pioWriteWords.clear();
            normIntrSts |= SDHCI_INT_BUF_WR_RDY;
            break;
        case 35:
            eraseStartLba = arg;
            resp[0] = (4U << 9) | (1U << 8);
            break;
        case 36:
            eraseEndLba = arg;
            resp[0] = (4U << 9) | (1U << 8);
            break;
        case 38:
            ++eraseCmd38Count;
            for (uint32_t lba = eraseStartLba; lba <= eraseEndLba && lba < kStorageWindowSectors; ++lba) {
                std::memset(storage.data() + (lba * 512U), 0xFF, 512U);
            }
            resp[0] = (4U << 9) | (1U << 8);
            normIntrSts |= SDHCI_INT_XFER_COMPLETE;
            break;
        default:
            resp[0] = (4U << 9) | (1U << 8);
            break;
        }
    }

    uint32_t rd32(uint32_t off)
    {
        if (off == SDHCI_REG_RESP0) return resp[0];
        if (off == SDHCI_REG_RESP1) return resp[1];
        if (off == SDHCI_REG_RESP2) return resp[2];
        if (off == SDHCI_REG_RESP3) return resp[3];
        if (off == SDHCI_REG_PRESENT_STATE) return SDHCI_PSR_DAT0_LEVEL;
        if (off == SDHCI_REG_CAPS_LO) return capsLo;
        if (off == SDHCI_REG_BUF_DATA) {
            uint32_t v = 0U;
            if (!pioReadWords.empty()) {
                v = pioReadWords.front();
                pioReadWords.pop_front();
                if (pioReadWords.empty()) {
                    normIntrSts |= SDHCI_INT_XFER_COMPLETE;
                } else if ((pioReadWords.size() % 128U) == 0U) {
                    normIntrSts |= SDHCI_INT_BUF_RD_RDY;
                }
            }
            return v;
        }
        return 0U;
    }

    void wr32(uint32_t off, uint32_t val)
    {
        if (off == SDHCI_REG_ARG) {
            arg = val;
            return;
        }
        if (off == SDHCI_REG_BUF_DATA) {
            pioWriteWords.push_back(val);
            const size_t totalWords = static_cast<size_t>(pendingWriteBlocks) * 128U;
            if (pioWriteWords.size() >= totalWords) {
                for (uint32_t b = 0; b < pendingWriteBlocks; ++b) {
                    if (pendingWriteLba + b < kStorageWindowSectors) {
                        uint8_t *dst = reinterpret_cast<uint8_t *>(storage.data()) + ((pendingWriteLba + b) * 512U);
                        for (uint32_t w = 0; w < 128U; ++w) {
                            const uint32_t word = pioWriteWords[b * 128U + w];
                            dst[w * 4U + 0U] = static_cast<uint8_t>(word & 0xFFU);
                            dst[w * 4U + 1U] = static_cast<uint8_t>((word >> 8) & 0xFFU);
                            dst[w * 4U + 2U] = static_cast<uint8_t>((word >> 16) & 0xFFU);
                            dst[w * 4U + 3U] = static_cast<uint8_t>((word >> 24) & 0xFFU);
                        }
                    }
                }
                normIntrSts |= SDHCI_INT_XFER_COMPLETE;
            } else if ((pioWriteWords.size() % 128U) == 0U) {
                normIntrSts |= SDHCI_INT_BUF_WR_RDY;
            }
        }
    }

    uint16_t rd16(uint32_t off)
    {
        if (off == SDHCI_REG_BLK_SIZE) return blkSize;
        if (off == SDHCI_REG_BLK_CNT) return blkCnt;
        if (off == SDHCI_REG_XFER_MODE) return xferMode;
        if (off == SDHCI_REG_CLK_CTRL) return clkCtrl;
        if (off == SDHCI_REG_NORM_INTR_STS) return normIntrSts;
        if (off == SDHCI_REG_ERR_INTR_STS) return errIntrSts;
        return 0U;
    }

    void wr16(uint32_t off, uint16_t val)
    {
        if (off == SDHCI_REG_BLK_SIZE) { blkSize = val; return; }
        if (off == SDHCI_REG_BLK_CNT) { blkCnt = val; return; }
        if (off == SDHCI_REG_XFER_MODE) { xferMode = val; return; }
        if (off == SDHCI_REG_CLK_CTRL) {
            clkCtrl = val;
            if ((val & SDHCI_CLK_INT_EN) != 0U) {
                clkCtrl |= SDHCI_CLK_INT_STABLE;
            }
            return;
        }
        if (off == SDHCI_REG_NORM_INTR_STS) { normIntrSts = static_cast<uint16_t>(normIntrSts & ~val); return; }
        if (off == SDHCI_REG_ERR_INTR_STS) { errIntrSts = static_cast<uint16_t>(errIntrSts & ~val); return; }
        if (off == SDHCI_REG_NORM_INTR_STS_EN) { normIntrStsEn = val; return; }
        if (off == SDHCI_REG_ERR_INTR_STS_EN) { errIntrStsEn = val; return; }
        if (off == SDHCI_REG_CMD) { executeCmd(val); return; }
    }

    uint8_t rd8(uint32_t off)
    {
        if (off == SDHCI_REG_HOST_CTRL1) return hostCtrl1;
        if (off == SDHCI_REG_PWR_CTRL) return pwrCtrl;
        if (off == SDHCI_REG_TIMEOUT_CTRL) return timeoutCtrl;
        if (off == SDHCI_REG_SW_RST) return 0U; /* Reset clears immediately in simulator */
        return 0U;
    }

    void wr8(uint32_t off, uint8_t val)
    {
        if (off == SDHCI_REG_HOST_CTRL1) { hostCtrl1 = val; return; }
        if (off == SDHCI_REG_PWR_CTRL) { pwrCtrl = val; return; }
        if (off == SDHCI_REG_TIMEOUT_CTRL) { timeoutCtrl = val; return; }
        if (off == SDHCI_REG_SW_RST) { swRst = val; return; }
    }
};

MockSdhciEmmcHardware g_sd;

uint32_t sdHostRd32(uint32_t off) { return g_sd.rd32(off); }
void     sdHostWr32(uint32_t off, uint32_t val) { g_sd.wr32(off, val); }
uint16_t sdHostRd16(uint32_t off) { return g_sd.rd16(off); }
void     sdHostWr16(uint32_t off, uint16_t val) { g_sd.wr16(off, val); }
uint8_t  sdHostRd8(uint32_t off) { return g_sd.rd8(off); }
void     sdHostWr8(uint32_t off, uint8_t val) { g_sd.wr8(off, val); }

} // namespace

class TestTargetFlasherC : public QObject {
    Q_OBJECT
private slots:
    void init()
    {
        g_hw.reset();
        gqspi_set_host_mmio(&hostWrite, &hostRead);
        g_sd.reset();
        sdhci_set_host_mmio(&sdHostRd32, &sdHostWr32, &sdHostRd16, &sdHostWr16, &sdHostRd8, &sdHostWr8);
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

    void testEmmcInitAutoClearPartCfgAndBusWidth()
    {
        /* Simulate eMMC previously configured to boot from Boot Partition 1 (EXT_CSD[179] = 0x48) */
        g_sd.extCsd[179] = 0x48U;

        EmmcInfo info{};
        QCOMPARE(emmc_init(&info), static_cast<int>(K26_EMMC_ERR_NONE));
        QCOMPARE(g_sd.pwrCtrl, static_cast<uint8_t>(0x0BU)); /* 1.8V + Bus Power ON */
        QCOMPARE(info.mid, static_cast<uint8_t>(0x13U));
        QCOMPARE(QString::fromLatin1(info.pnm), QStringLiteral("S0J9K8"));
        QCOMPARE(info.sector_count, MockSdhciEmmcHardware::kTotalSectors);
        QCOMPARE(info.part_cfg_before, static_cast<uint8_t>(0x48U));
        QCOMPARE(info.part_cfg_after, static_cast<uint8_t>(0x00U));
        QCOMPARE(info.part_cfg_cleared, static_cast<uint8_t>(1U));
        QCOMPARE(g_sd.extCsd[179], static_cast<uint8_t>(0x00U));
        QCOMPARE(info.bus_width, static_cast<uint8_t>(8U));
        QVERIFY((g_sd.hostCtrl1 & SDHCI_HCTL1_EXT_DAT_8BIT) != 0U);
        QCOMPARE(info.clk_mhz, static_cast<uint8_t>(25U));
    }

    void testEmmcWriteReadMultiBlockAndErase()
    {
        EmmcInfo info{};
        QCOMPARE(emmc_init(&info), static_cast<int>(K26_EMMC_ERR_NONE));

        /* Write 140 blocks (70 KB > 128-block chunk boundary!) starting at LBA 3144 */
        QByteArray payload(140 * 512, '\0');
        for (int i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<char>((i * 43 + 7) & 0xFF);
        }
        QCOMPARE(emmc_write_blocks(&info, 3144U, 140U, reinterpret_cast<const uint8_t *>(payload.constData())),
                 static_cast<int>(K26_EMMC_ERR_NONE));
        QVERIFY(g_sd.cmd25Count >= 2); /* 128 + 12 blocks */

        /* Read back 140 blocks and verify byte-for-byte + IEEE CRC32 match */
        QByteArray readback(140 * 512, '\0');
        QCOMPARE(emmc_read_blocks(&info, 3144U, 140U, reinterpret_cast<uint8_t *>(readback.data())),
                 static_cast<int>(K26_EMMC_ERR_NONE));
        QVERIFY(g_sd.cmd18Count >= 2);
        QCOMPARE(readback, payload);
        QCOMPARE(k26_crc32_compute(reinterpret_cast<const uint8_t *>(readback.constData()), readback.size()),
                 FirmwareValidator::computeCrc32(payload));

        /* Plant non-zero signatures at MBR (LBA 0) and VBR (LBA 2048), then erase LBA 0..3000 */
        QByteArray mbr(512, '\xAA');
        QCOMPARE(emmc_write_blocks(&info, 0U, 1U, reinterpret_cast<const uint8_t *>(mbr.constData())), 0);
        QCOMPARE(emmc_write_blocks(&info, 2048U, 1U, reinterpret_cast<const uint8_t *>(mbr.constData())), 0);

        QCOMPARE(emmc_erase_range(&info, 0U, 3000U), static_cast<int>(K26_EMMC_ERR_NONE));
        QCOMPARE(g_sd.eraseCmd38Count, 1);

        /* Verify MBR (LBA 0) and VBR (LBA 2048) were explicitly zero-wiped */
        QByteArray checkSec(512, '\x55');
        QCOMPARE(emmc_read_blocks(&info, 0U, 1U, reinterpret_cast<uint8_t *>(checkSec.data())), 0);
        QCOMPARE(checkSec, QByteArray(512, '\x00'));
        QCOMPARE(emmc_read_blocks(&info, 2048U, 1U, reinterpret_cast<uint8_t *>(checkSec.data())), 0);
        QCOMPARE(checkSec, QByteArray(512, '\x00'));

        /* Out-of-range LBA rejected */
        QCOMPARE(emmc_write_blocks(&info, info.sector_count, 1U, reinterpret_cast<const uint8_t *>(mbr.constData())),
                 static_cast<int>(K26_EMMC_ERR_OUT_OF_RANGE));
    }

    void testEmmcWriteProtectAndPartCfgFailure()
    {
        /* 1. CSD permanent write protect fails with K26_EMMC_ERR_WP_LOCKED */
        g_sd.csdWriteProtected = true;
        EmmcInfo info{};
        QCOMPARE(emmc_init(&info), static_cast<int>(K26_EMMC_ERR_WP_LOCKED));

        /* 2. EXT_CSD[171] US_PERM_WP_EN fails with K26_EMMC_ERR_WP_LOCKED */
        g_sd.reset();
        g_sd.extCsd[171] = 0x04U;
        QCOMPARE(emmc_init(&info), static_cast<int>(K26_EMMC_ERR_WP_LOCKED));

        /* 3. Locked EXT_CSD[179] that refuses to clear returns K26_EMMC_ERR_PART_CFG_FAIL */
        g_sd.reset();
        g_sd.extCsd[179] = 0x48U;
        g_sd.lockPartCfg = true;
        QCOMPARE(emmc_init(&info), static_cast<int>(K26_EMMC_ERR_PART_CFG_FAIL));
    }
};

QTEST_MAIN(TestTargetFlasherC)
#include "test_target_flasher_c.moc"
