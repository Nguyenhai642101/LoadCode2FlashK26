#include "emmc.h"
#include "sdhci.h"
#include "mailbox_emmc.h"

/* JEDEC eMMC 5.1 Constants */
#define EMMC_RCA                   1U
#define EMMC_RCA_ARG               (EMMC_RCA << 16)
#define EMMC_OCR_HCS_1V8           0x40FF8080U /* Sector mode + 1.8V/dual-voltage */
#define EMMC_OCR_READY             (1U << 31)

/* Card Status R1 bits */
#define EMMC_R1_SWITCH_ERROR       (1U << 7)
#define EMMC_R1_READY_FOR_DATA     (1U << 8)
#define EMMC_R1_STATE_MASK         (0x0FU << 9)
#define EMMC_R1_STATE_TRAN         (4U << 9)
#define EMMC_R1_WP_VIOLATION       (1U << 26)
#define EMMC_R1_ERROR_MASK         0xFDF90080U /* Permanent/fatal card errors incl. SWITCH_ERROR */

/* EXT_CSD byte indices */
#define EXT_CSD_USER_WP            171U
#define EXT_CSD_PART_CFG           179U
#define EXT_CSD_BUS_WIDTH          183U
#define EXT_CSD_REV                192U
#define EXT_CSD_SEC_CNT_0          212U

/* CMD6 SWITCH argument helper: [31:26]=0, [25:24]=Access(3=WriteByte), [23:16]=Index, [15:8]=Value */
#define EMMC_SWITCH_WRITE_BYTE(idx, val) \
    ((3U << 24) | (((uint32_t)(idx) & 0xFFU) << 16) | (((uint32_t)(val) & 0xFFU) << 8))

/* Max blocks per CMD18/CMD25 transfer (128 * 512 = 64 KB) */
#define EMMC_MAX_XFER_BLOCKS       128U
#define EMMC_OCR_POLL_LIMIT        20000U
#define EMMC_STATUS_POLL_LIMIT     200000U

static uint8_t g_ext_csd[512];
static uint8_t g_zero_sector[512];

static int emmc_wait_ready(uint32_t *out_status)
{
    SdhciCmd cmd;
    cmd.cmd_index = 13U; /* SEND_STATUS */
    cmd.resp_flags = SDHCI_RESP_R1;
    cmd.arg = EMMC_RCA_ARG;
    cmd.block_size = 0U;
    cmd.block_count = 0U;
    cmd.is_read = 0U;
    cmd.use_auto_cmd12 = 0U;
    cmd.data_in = NULL;
    cmd.data_out = NULL;

    for (uint32_t i = 0U; i < EMMC_STATUS_POLL_LIMIT; ++i) {
        uint32_t resp[4] = {0U, 0U, 0U, 0U};
        int rc = sdhci_send_cmd(&cmd, resp);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }
        uint32_t st = resp[0];
        if (out_status != NULL) {
            *out_status = st;
        }
        if ((st & EMMC_R1_WP_VIOLATION) != 0U) {
            return K26_EMMC_ERR_WP_LOCKED;
        }
        if ((st & EMMC_R1_ERROR_MASK) != 0U) {
            return K26_EMMC_ERR_CARD_STATUS;
        }
        if ((st & EMMC_R1_READY_FOR_DATA) != 0U && (st & EMMC_R1_STATE_MASK) == EMMC_R1_STATE_TRAN) {
            return K26_EMMC_ERR_NONE;
        }
    }
    return K26_EMMC_ERR_DATA_TIMEOUT;
}

static int emmc_switch_byte(uint8_t index, uint8_t value)
{
    SdhciCmd cmd;
    cmd.cmd_index = 6U; /* SWITCH */
    cmd.resp_flags = SDHCI_RESP_R1B;
    cmd.arg = EMMC_SWITCH_WRITE_BYTE(index, value);
    cmd.block_size = 0U;
    cmd.block_count = 0U;
    cmd.is_read = 0U;
    cmd.use_auto_cmd12 = 0U;
    cmd.data_in = NULL;
    cmd.data_out = NULL;

    uint32_t resp[4] = {0U, 0U, 0U, 0U};
    int rc = sdhci_send_cmd(&cmd, resp);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    uint32_t st = 0U;
    rc = emmc_wait_ready(&st);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }
    if ((st & EMMC_R1_SWITCH_ERROR) != 0U) {
        return K26_EMMC_ERR_CARD_STATUS;
    }
    return K26_EMMC_ERR_NONE;
}

static int emmc_read_ext_csd(uint8_t out_buf[512])
{
    SdhciCmd cmd;
    cmd.cmd_index = 8U; /* SEND_EXT_CSD */
    cmd.resp_flags = SDHCI_RESP_R1;
    cmd.arg = 0U;
    cmd.block_size = K26_EMMC_BLOCK_SIZE;
    cmd.block_count = 1U;
    cmd.is_read = 1U;
    cmd.use_auto_cmd12 = 0U;
    cmd.data_in = out_buf;
    cmd.data_out = NULL;

    uint32_t resp[4] = {0U, 0U, 0U, 0U};
    int rc = sdhci_send_cmd(&cmd, resp);
    if (rc != K26_EMMC_ERR_NONE) {
        return K26_EMMC_ERR_EXT_CSD_FAIL;
    }
    return K26_EMMC_ERR_NONE;
}

int emmc_init(EmmcInfo *info)
{
    if (info == NULL) {
        return K26_EMMC_ERR_UNKNOWN_CMD;
    }

    info->sector_count = 0U;
    info->cid_info = 0U;
    info->mid = 0U;
    for (int i = 0; i < 7; ++i) {
        info->pnm[i] = '\0';
    }
    info->ext_csd_rev = 0U;
    info->part_cfg_before = 0U;
    info->part_cfg_after = 0U;
    info->part_cfg_cleared = 0U;
    info->user_wp = 0U;
    info->bus_width = 1U;
    info->clk_mhz = 0U;

    uint32_t base_clk_mhz = 0U;
    int rc = sdhci_init(&base_clk_mhz);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* 1. CMD0: GO_IDLE_STATE */
    SdhciCmd cmd;
    cmd.cmd_index = 0U;
    cmd.resp_flags = SDHCI_RESP_NONE;
    cmd.arg = 0U;
    cmd.block_size = 0U;
    cmd.block_count = 0U;
    cmd.is_read = 0U;
    cmd.use_auto_cmd12 = 0U;
    cmd.data_in = NULL;
    cmd.data_out = NULL;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* 2. CMD1: SEND_OP_COND until card power-up busy bit (31) is set */
    cmd.cmd_index = 1U;
    cmd.resp_flags = SDHCI_RESP_R3;
    cmd.arg = EMMC_OCR_HCS_1V8;
    int ocr_ready = 0;
    for (uint32_t i = 0U; i < EMMC_OCR_POLL_LIMIT; ++i) {
        uint32_t resp[4] = {0U, 0U, 0U, 0U};
        rc = sdhci_send_cmd(&cmd, resp);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }
        if ((resp[0] & EMMC_OCR_READY) != 0U) {
            ocr_ready = 1;
            break;
        }
    }
    if (!ocr_ready) {
        return K26_EMMC_ERR_OCR_TIMEOUT;
    }

    /* 3. CMD2: ALL_SEND_CID (R2 136-bit response, shifted right by 8 bits in SDHCI RESP[3:0]) */
    cmd.cmd_index = 2U;
    cmd.resp_flags = SDHCI_RESP_R2;
    cmd.arg = 0U;
    uint32_t cid[4] = {0U, 0U, 0U, 0U};
    rc = sdhci_send_cmd(&cmd, cid);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    info->mid = (uint8_t)((cid[3] >> 16) & 0xFFU);
    info->pnm[0] = (char)((cid[2] >> 24) & 0xFFU);
    info->pnm[1] = (char)((cid[2] >> 16) & 0xFFU);
    info->pnm[2] = (char)((cid[2] >> 8) & 0xFFU);
    info->pnm[3] = (char)(cid[2] & 0xFFU);
    info->pnm[4] = (char)((cid[1] >> 24) & 0xFFU);
    info->pnm[5] = (char)((cid[1] >> 16) & 0xFFU);
    info->pnm[6] = '\0';
    info->cid_info = (((uint32_t)info->mid) << 24) |
                     (((uint32_t)(uint8_t)info->pnm[0]) << 16) |
                     (((uint32_t)(uint8_t)info->pnm[1]) << 8) |
                     ((uint32_t)(uint8_t)info->pnm[2]);

    /* 4. CMD3: SET_RELATIVE_ADDR (RCA = 1) */
    cmd.cmd_index = 3U;
    cmd.resp_flags = SDHCI_RESP_R1;
    cmd.arg = EMMC_RCA_ARG;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* 5. CMD9: SEND_CSD (check full-card permanent/temporary write-protect bits [13:12]) */
    cmd.cmd_index = 9U;
    cmd.resp_flags = SDHCI_RESP_R2;
    cmd.arg = EMMC_RCA_ARG;
    uint32_t csd[4] = {0U, 0U, 0U, 0U};
    rc = sdhci_send_cmd(&cmd, csd);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }
    /* In SDHCI R2, CSD bits [13:12] map to csd[0] bits [5:4] */
    const uint32_t csd_wp = (csd[0] >> 4) & 0x03U;

    /* 6. CMD7: SELECT_CARD */
    cmd.cmd_index = 7U;
    cmd.resp_flags = SDHCI_RESP_R1B;
    cmd.arg = EMMC_RCA_ARG;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* 7. CMD16: SET_BLOCKLEN = 512 */
    cmd.cmd_index = 16U;
    cmd.resp_flags = SDHCI_RESP_R1;
    cmd.arg = K26_EMMC_BLOCK_SIZE;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* 8. CMD8: SEND_EXT_CSD (512 bytes) */
    rc = emmc_read_ext_csd(g_ext_csd);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    info->sector_count = ((uint32_t)g_ext_csd[EXT_CSD_SEC_CNT_0 + 0U]) |
                         ((uint32_t)g_ext_csd[EXT_CSD_SEC_CNT_0 + 1U] << 8) |
                         ((uint32_t)g_ext_csd[EXT_CSD_SEC_CNT_0 + 2U] << 16) |
                         ((uint32_t)g_ext_csd[EXT_CSD_SEC_CNT_0 + 3U] << 24);
    if (info->sector_count == 0U) {
        return K26_EMMC_ERR_EXT_CSD_FAIL;
    }

    info->ext_csd_rev = g_ext_csd[EXT_CSD_REV];
    info->part_cfg_before = g_ext_csd[EXT_CSD_PART_CFG];
    info->part_cfg_after = info->part_cfg_before;
    info->user_wp = g_ext_csd[EXT_CSD_USER_WP];

    /* Fail immediately if card-level WP or permanent User Area WP is locked */
    if (csd_wp != 0U || (info->user_wp & 0x04U) != 0U) {
        return K26_EMMC_ERR_WP_LOCKED;
    }

    /* 9. Ensure EXT_CSD[179] PARTITION_CONFIG targets User Data Area (0x00) for ZynqMP eMMC18 boot */
    if ((info->part_cfg_before & 0x3FU) != 0x00U) {
        rc = emmc_switch_byte(EXT_CSD_PART_CFG, 0x00U);
        if (rc != K26_EMMC_ERR_NONE) {
            return K26_EMMC_ERR_PART_CFG_FAIL;
        }
        rc = emmc_read_ext_csd(g_ext_csd);
        if (rc != K26_EMMC_ERR_NONE) {
            return K26_EMMC_ERR_PART_CFG_FAIL;
        }
        info->part_cfg_after = g_ext_csd[EXT_CSD_PART_CFG];
        if ((info->part_cfg_after & 0x3FU) != 0x00U) {
            return K26_EMMC_ERR_PART_CFG_FAIL;
        }
        info->part_cfg_cleared = 1U;
    }

    /* 10. Switch eMMC & SDHCI to 8-bit SDR bus width (fallback to 4-bit / 1-bit if declined) */
    if (emmc_switch_byte(EXT_CSD_BUS_WIDTH, 2U) == K26_EMMC_ERR_NONE) {
        sdhci_set_bus_width(8U);
        info->bus_width = 8U;
    } else if (emmc_switch_byte(EXT_CSD_BUS_WIDTH, 1U) == K26_EMMC_ERR_NONE) {
        sdhci_set_bus_width(4U);
        info->bus_width = 4U;
    } else {
        sdhci_set_bus_width(1U);
        info->bus_width = 1U;
    }

    /* 11. Raise clock to 25 MHz SDR (reliable across all K26 SOMs without HS200 tuning) */
    uint32_t actual_khz = 0U;
    rc = sdhci_set_clock(25000U, &actual_khz);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }
    info->clk_mhz = (uint8_t)(actual_khz / 1000U);

    return K26_EMMC_ERR_NONE;
}

int emmc_write_blocks(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count, const uint8_t *buf)
{
    if (info == NULL || buf == NULL || block_count == 0U) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }
    if (start_lba >= info->sector_count || block_count > (info->sector_count - start_lba)) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }

    uint32_t done = 0U;
    while (done < block_count) {
        uint32_t chunk = block_count - done;
        if (chunk > EMMC_MAX_XFER_BLOCKS) {
            chunk = EMMC_MAX_XFER_BLOCKS;
        }

        SdhciCmd cmd;
        cmd.cmd_index = (chunk > 1U) ? 25U : 24U; /* WRITE_MULTIPLE_BLOCK / WRITE_BLOCK */
        cmd.resp_flags = SDHCI_RESP_R1;
        cmd.arg = start_lba + done;
        cmd.block_size = K26_EMMC_BLOCK_SIZE;
        cmd.block_count = (uint16_t)chunk;
        cmd.is_read = 0U;
        cmd.use_auto_cmd12 = (chunk > 1U) ? 1U : 0U;
        cmd.data_in = NULL;
        cmd.data_out = buf + ((size_t)done * K26_EMMC_BLOCK_SIZE);

        uint32_t resp[4] = {0U, 0U, 0U, 0U};
        int rc = sdhci_send_cmd(&cmd, resp);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }
        if ((resp[0] & EMMC_R1_WP_VIOLATION) != 0U) {
            return K26_EMMC_ERR_WP_LOCKED;
        }

        rc = emmc_wait_ready(NULL);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }

        done += chunk;
    }

    return K26_EMMC_ERR_NONE;
}

int emmc_read_blocks(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count, uint8_t *buf)
{
    if (info == NULL || buf == NULL || block_count == 0U) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }
    if (start_lba >= info->sector_count || block_count > (info->sector_count - start_lba)) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }

    uint32_t done = 0U;
    while (done < block_count) {
        uint32_t chunk = block_count - done;
        if (chunk > EMMC_MAX_XFER_BLOCKS) {
            chunk = EMMC_MAX_XFER_BLOCKS;
        }

        SdhciCmd cmd;
        cmd.cmd_index = (chunk > 1U) ? 18U : 17U; /* READ_MULTIPLE_BLOCK / READ_SINGLE_BLOCK */
        cmd.resp_flags = SDHCI_RESP_R1;
        cmd.arg = start_lba + done;
        cmd.block_size = K26_EMMC_BLOCK_SIZE;
        cmd.block_count = (uint16_t)chunk;
        cmd.is_read = 1U;
        cmd.use_auto_cmd12 = (chunk > 1U) ? 1U : 0U;
        cmd.data_in = buf + ((size_t)done * K26_EMMC_BLOCK_SIZE);
        cmd.data_out = NULL;

        uint32_t resp[4] = {0U, 0U, 0U, 0U};
        int rc = sdhci_send_cmd(&cmd, resp);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }

        rc = emmc_wait_ready(NULL);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }

        done += chunk;
    }

    return K26_EMMC_ERR_NONE;
}

int emmc_erase_range(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count)
{
    if (info == NULL || block_count == 0U) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }
    if (start_lba >= info->sector_count || block_count > (info->sector_count - start_lba)) {
        return K26_EMMC_ERR_OUT_OF_RANGE;
    }

    const uint32_t end_lba = start_lba + block_count - 1U;

    /* 1. CMD35: ERASE_GROUP_START */
    SdhciCmd cmd;
    cmd.cmd_index = 35U;
    cmd.resp_flags = SDHCI_RESP_R1;
    cmd.arg = start_lba;
    cmd.block_size = 0U;
    cmd.block_count = 0U;
    cmd.is_read = 0U;
    cmd.use_auto_cmd12 = 0U;
    cmd.data_in = NULL;
    cmd.data_out = NULL;
    int rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return K26_EMMC_ERR_ERASE_FAIL;
    }

    /* 2. CMD36: ERASE_GROUP_END */
    cmd.cmd_index = 36U;
    cmd.arg = end_lba;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return K26_EMMC_ERR_ERASE_FAIL;
    }

    /* 3. CMD38: ERASE (arg 0 = standard JEDEC erase) */
    cmd.cmd_index = 38U;
    cmd.resp_flags = SDHCI_RESP_R1B;
    cmd.arg = 0U;
    rc = sdhci_send_cmd(&cmd, NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return K26_EMMC_ERR_ERASE_FAIL;
    }

    rc = emmc_wait_ready(NULL);
    if (rc != K26_EMMC_ERR_NONE) {
        return (rc == K26_EMMC_ERR_WP_LOCKED) ? rc : K26_EMMC_ERR_ERASE_FAIL;
    }

    /* Explicitly zero MBR (LBA 0) and Partition 1 VBR (LBA 2048) if covered by range */
    for (uint32_t i = 0U; i < K26_EMMC_BLOCK_SIZE; ++i) {
        g_zero_sector[i] = 0x00U;
    }
    if (start_lba == 0U) {
        rc = emmc_write_blocks(info, 0U, 1U, g_zero_sector);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }
    }
    if (start_lba <= 2048U && end_lba >= 2048U && info->sector_count > 2048U) {
        rc = emmc_write_blocks(info, 2048U, 1U, g_zero_sector);
        if (rc != K26_EMMC_ERR_NONE) {
            return rc;
        }
    }

    return K26_EMMC_ERR_NONE;
}
