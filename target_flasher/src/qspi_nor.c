#include "qspi_nor.h"
#include "gqspi.h"
#include "mailbox.h"

/* Standard SPI NOR 4-Byte Address Commands (Micron MT25QU512 / MT25QL512 & compatible) */
#define CMD_RSTEN          0x66U  /* Reset Enable */
#define CMD_RSTMEM         0x99U  /* Reset Memory (restores default 1-bit SPI mode) */
#define CMD_RDID           0x9FU  /* Read JEDEC ID (3 bytes) */
#define CMD_WREN           0x06U  /* Write Enable */
#define CMD_WRSR           0x01U  /* Write Status Register */
#define CMD_RDSR           0x05U  /* Read Status Register (bit 0 = WIP, bits [6:2] = BP3/TB/BP2/BP1/BP0) */
#define CMD_RDFSR          0x70U  /* Micron Read Flag Status Register (bit 7 = Ready) */
#define CMD_CLRFSR         0x50U  /* Micron Clear Flag Status Register */
#define CMD_SE_4B          0xDCU  /* 64 KB Sector Erase (4-byte address) */
#define CMD_PP_4B          0x12U  /* Page Program up to 256B (4-byte address) */
#define CMD_FAST_READ_4B   0x0CU  /* Fast Read (4-byte address + 1 dummy byte) */

#define SR_WIP_BIT         0x01U
#define SR_BP_MASK         0x7CU  /* Bits [6:2]: BP3, TB, BP2, BP1, BP0 */
#define FSR_READY_BIT      0x80U
#define FSR_ERASE_ERR_BIT  0x20U
#define FSR_PROG_ERR_BIT   0x10U
#define FSR_PROT_ERR_BIT   0x02U

#define MFG_MICRON         0x20U
#define MFG_SPANSION       0x01U
#define MFG_ISSI           0x9DU
#define MFG_MACRONIX       0xC2U
#define MFG_WINBOND        0xEFU
#define MFG_GIGADEVICE     0xC8U

#define WAIT_READY_LOOPS   5000000U

static void short_delay(uint32_t iters)
{
    for (volatile uint32_t i = 0; i < iters; ++i) {
#ifndef K26_HOST_TEST
        __asm__ volatile("nop");
#endif
    }
}

static int write_enable(void)
{
    uint8_t cmd = CMD_WREN;
    return gqspi_xfer(&cmd, 1U, NULL, 0U);
}

static int clear_micron_fsr(void)
{
    uint8_t cmd = CMD_CLRFSR;
    return gqspi_xfer(&cmd, 1U, NULL, 0U);
}

static int soft_reset_flash(void)
{
    uint8_t rsten = CMD_RSTEN;
    uint8_t rstmem = CMD_RSTMEM;
    int rc = gqspi_xfer(&rsten, 1U, NULL, 0U);
    if (rc != 0) {
        return rc;
    }
    rc = gqspi_xfer(&rstmem, 1U, NULL, 0U);
    if (rc != 0) {
        return rc;
    }
    /* Micron tSHSL3 / software reset recovery time >= 30 us */
    short_delay(50000U);
    return 0;
}

static int wait_flash_ready(const QspiFlashInfo *info, int is_erase)
{
    uint8_t rdsr = CMD_RDSR;
    uint8_t rdfsr = CMD_RDFSR;
    uint8_t sr = 0xFFU;
    uint8_t fsr = 0x00U;

    for (uint32_t i = 0; i < WAIT_READY_LOOPS; ++i) {
        int rc = gqspi_xfer(&rdsr, 1U, &sr, 1U);
        if (rc != 0) {
            return rc;
        }
        if ((sr & SR_WIP_BIT) != 0U) {
            continue;
        }

        if (info->is_micron) {
            rc = gqspi_xfer(&rdfsr, 1U, &fsr, 1U);
            if (rc != 0) {
                return rc;
            }
            if ((fsr & FSR_READY_BIT) == 0U) {
                continue;
            }
            if (is_erase && (fsr & (FSR_ERASE_ERR_BIT | FSR_PROT_ERR_BIT))) {
                (void)clear_micron_fsr();
                return K26_ERR_ERASE_FSR_FAIL;
            }
            if (!is_erase && (fsr & (FSR_PROG_ERR_BIT | FSR_PROT_ERR_BIT))) {
                (void)clear_micron_fsr();
                return K26_ERR_PROG_FSR_FAIL;
            }
        }
        return 0;
    }
    return is_erase ? K26_ERR_ERASE_TIMEOUT : K26_ERR_PROG_TIMEOUT;
}

static uint32_t decode_capacity_bytes(uint8_t cap_code)
{
    /*
     * Standard JEDEC capacity encoding:
     * 0x17 = 8 MB  (64 Mb)
     * 0x18 = 16 MB (128 Mb)
     * 0x19 = 32 MB (256 Mb)
     * 0x20 = 64 MB (512 Mb) -- Micron MT25QU512/MT25QL512 uses 0x20 (not 0x1A!)
     * 0x1A = 64 MB (512 Mb) -- Winbond/Macronix/ISSI
     * 0x21 = 128 MB (1 Gb)  -- Micron
     * 0x1B = 128 MB (1 Gb)  -- Others
     */
    switch (cap_code) {
    case 0x17U: return 8U * 1024U * 1024U;
    case 0x18U: return 16U * 1024U * 1024U;
    case 0x19U: return 32U * 1024U * 1024U;
    case 0x1AU:
    case 0x20U: return 64U * 1024U * 1024U;
    case 0x1BU:
    case 0x21U: return 128U * 1024U * 1024U;
    default:    return 0U;
    }
}

int qspi_nor_probe(QspiFlashInfo *info)
{
    if (!info) {
        return K26_ERR_BAD_JEDEC;
    }

    int rc = soft_reset_flash();
    if (rc != 0) {
        return rc;
    }

    uint8_t cmd = CMD_RDID;
    uint8_t id[3] = {0, 0, 0};

    rc = gqspi_xfer(&cmd, 1U, id, 3U);
    if (rc != 0) {
        return rc;
    }

    /* Reject dead bus (all 0x00 or all 0xFF) */
    if ((id[0] == 0x00U && id[1] == 0x00U && id[2] == 0x00U) ||
        (id[0] == 0xFFU && id[1] == 0xFFU && id[2] == 0xFFU)) {
        return K26_ERR_BAD_JEDEC;
    }

    uint32_t size = decode_capacity_bytes(id[2]);
    if (size == 0U) {
        /* Fallback for known vendors with non-standard capacity code: assume K26 64MB */
        if (id[0] == MFG_MICRON || id[0] == MFG_WINBOND ||
            id[0] == MFG_MACRONIX || id[0] == MFG_ISSI ||
            id[0] == MFG_SPANSION || id[0] == MFG_GIGADEVICE) {
            size = K26_QSPI_MAX_SIZE;
        } else {
            return K26_ERR_BAD_JEDEC;
        }
    }

    info->jedec_id   = ((uint32_t)id[0] << 16) | ((uint32_t)id[1] << 8) | (uint32_t)id[2];
    info->size_bytes = size;
    info->is_micron  = (id[0] == MFG_MICRON) ? 1U : 0U;

    if (info->is_micron) {
        (void)clear_micron_fsr();
    }

    /* Unlock any non-volatile Block Protection bits (BP3/TB/BP2/BP1/BP0) */
    rc = qspi_nor_unlock_bp(info);
    if (rc != 0) {
        return rc;
    }
    return 0;
}

int qspi_nor_unlock_bp(const QspiFlashInfo *info)
{
    if (!info) {
        return K26_ERR_NOT_INITIALIZED;
    }

    uint8_t rdsr = CMD_RDSR;
    uint8_t sr = 0x00U;
    int rc = gqspi_xfer(&rdsr, 1U, &sr, 1U);
    if (rc != 0) {
        return rc;
    }

    if ((sr & SR_BP_MASK) == 0U) {
        return 0; /* Already unlocked */
    }

    rc = write_enable();
    if (rc != 0) {
        return rc;
    }

    uint8_t wrsr[2] = { CMD_WRSR, 0x00U };
    rc = gqspi_xfer(wrsr, sizeof(wrsr), NULL, 0U);
    if (rc != 0) {
        return rc;
    }

    rc = wait_flash_ready(info, 0);
    if (rc != 0) {
        return rc;
    }

    /* Confirm BP bits cleared cleanly */
    sr = 0xFFU;
    rc = gqspi_xfer(&rdsr, 1U, &sr, 1U);
    if (rc != 0) {
        return rc;
    }
    if ((sr & SR_BP_MASK) != 0U) {
        return K26_ERR_BP_UNLOCK_FAIL;
    }
    return 0;
}

int qspi_nor_erase_64k(const QspiFlashInfo *info, uint32_t addr)
{
    int rc = write_enable();
    if (rc != 0) {
        return rc;
    }

    uint8_t cmd[5] = {
        CMD_SE_4B,
        (uint8_t)((addr >> 24) & 0xFFU),
        (uint8_t)((addr >> 16) & 0xFFU),
        (uint8_t)((addr >> 8)  & 0xFFU),
        (uint8_t)(addr & 0xFFU)
    };
    rc = gqspi_xfer(cmd, sizeof(cmd), NULL, 0U);
    if (rc != 0) {
        return rc;
    }

    return wait_flash_ready(info, 1);
}

int qspi_nor_program_page(const QspiFlashInfo *info, uint32_t addr,
                          const uint8_t *data, size_t len)
{
    if (!data || len == 0U || len > K26_QSPI_PAGE_SIZE) {
        return K26_ERR_OUT_OF_RANGE;
    }
    /* Prevent page wraparound across 256-byte page boundary */
    if (((addr % K26_QSPI_PAGE_SIZE) + len) > K26_QSPI_PAGE_SIZE) {
        return K26_ERR_OUT_OF_RANGE;
    }

    int rc = write_enable();
    if (rc != 0) {
        return rc;
    }

    uint8_t hdr[5] = {
        CMD_PP_4B,
        (uint8_t)((addr >> 24) & 0xFFU),
        (uint8_t)((addr >> 16) & 0xFFU),
        (uint8_t)((addr >> 8)  & 0xFFU),
        (uint8_t)(addr & 0xFFU)
    };

    rc = gqspi_cs_assert();
    if (rc != 0) {
        return rc;
    }
    rc = gqspi_tx(hdr, sizeof(hdr));
    if (rc == 0) {
        rc = gqspi_tx(data, len);
    }
    int deassert_rc = gqspi_cs_deassert();
    if (rc != 0) {
        return rc;
    }
    if (deassert_rc != 0) {
        return deassert_rc;
    }

    return wait_flash_ready(info, 0);
}

int qspi_nor_read(uint32_t addr, uint8_t *buf, size_t len)
{
    if (!buf || len == 0U) {
        return K26_ERR_OUT_OF_RANGE;
    }
    /* Fast Read 4-Byte (0x0C) + 4-byte address + 1 dummy byte (8 dummy clocks) */
    uint8_t hdr[6] = {
        CMD_FAST_READ_4B,
        (uint8_t)((addr >> 24) & 0xFFU),
        (uint8_t)((addr >> 16) & 0xFFU),
        (uint8_t)((addr >> 8)  & 0xFFU),
        (uint8_t)(addr & 0xFFU),
        0x00U
    };
    return gqspi_xfer(hdr, sizeof(hdr), buf, len);
}
