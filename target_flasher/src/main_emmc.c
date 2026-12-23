#include "mailbox_emmc.h"
#include "emmc.h"
#include "crc32.h"

static K26EmmcMailbox *const MB = (K26EmmcMailbox *)(uintptr_t)K26_EMMC_MAILBOX_ADDR;

static EmmcInfo g_emmc_info;
static int g_initialized = 0;

/* Scratch buffers in OCM BSS (8 KB readback buffer + 512 B partial tail sector pad) */
static uint8_t g_verify_buf[16U * K26_EMMC_BLOCK_SIZE];
static uint8_t g_tail_sector[K26_EMMC_BLOCK_SIZE];

static uint32_t test_ddr_staging(void)
{
    volatile uint32_t *ddr = (volatile uint32_t *)(uintptr_t)K26_EMMC_DDR_STAGING_ADDR;
    const uint32_t pat0 = 0xA55A1234U;
    const uint32_t pat1 = 0x5AA5FEDCU;
    const uint32_t pat2 = 0xDEADBEEFU;
    const uint32_t pat3 = 0x4B323645U;

    ddr[0] = pat0;
    ddr[1] = pat1;
    ddr[1024] = pat2;
    ddr[131071] = pat3; /* End of 512 KB staging area */
    __asm__ volatile("dsb sy" ::: "memory");

    if (ddr[0] != pat0 || ddr[1] != pat1 || ddr[1024] != pat2 || ddr[131071] != pat3) {
        return 0U;
    }
    return 1U;
}

static void handle_init(void)
{
    MB->progress_bytes = 0U;
    MB->cid_info = 0U;
    MB->sector_count = 0U;
    MB->ext_info = 0U;
    MB->ddr_ok = test_ddr_staging();

    int rc = emmc_init(&g_emmc_info);
    if (rc != K26_EMMC_ERR_NONE) {
        MB->error_code = (uint32_t)rc;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    g_initialized = 1;
    MB->cid_info     = g_emmc_info.cid_info;
    MB->sector_count = g_emmc_info.sector_count;
    MB->ext_info     = (((uint32_t)g_emmc_info.part_cfg_cleared) << 24) |
                       (((uint32_t)g_emmc_info.part_cfg_before) << 16) |
                       (((uint32_t)g_emmc_info.bus_width) << 8) |
                       ((uint32_t)g_emmc_info.clk_mhz);
    MB->error_code   = K26_EMMC_ERR_NONE;
    MB->status       = K26_EMMC_ST_OK;
}

static void handle_erase(void)
{
    if (!g_initialized) {
        MB->error_code = K26_EMMC_ERR_NOT_INITIALIZED;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    uint32_t start_lba = MB->start_lba;
    uint32_t sectors   = MB->length;
    if (sectors == 0U) {
        if (start_lba >= g_emmc_info.sector_count) {
            MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
            MB->status = K26_EMMC_ST_ERROR;
            return;
        }
        sectors = g_emmc_info.sector_count - start_lba;
    }

    if (start_lba >= g_emmc_info.sector_count || sectors > (g_emmc_info.sector_count - start_lba)) {
        MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    MB->progress_bytes = 0U;
    int rc = emmc_erase_range(&g_emmc_info, start_lba, sectors);
    if (rc != K26_EMMC_ERR_NONE) {
        MB->error_code = (uint32_t)rc;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    MB->progress_bytes = sectors;
    MB->error_code = K26_EMMC_ERR_NONE;
    MB->status = K26_EMMC_ST_OK;
}

static void handle_program(void)
{
    if (!g_initialized) {
        MB->error_code = K26_EMMC_ERR_NOT_INITIALIZED;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    uint32_t start_lba = MB->start_lba;
    uint32_t length    = MB->length;
    uint32_t buf_addr  = MB->buf_addr;
    uint32_t exp_crc   = MB->expected_crc32;

    if (length == 0U) {
        MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    const uint32_t total_blocks = (length + K26_EMMC_BLOCK_SIZE - 1U) / K26_EMMC_BLOCK_SIZE;
    if (start_lba >= g_emmc_info.sector_count || total_blocks > (g_emmc_info.sector_count - start_lba)) {
        MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    const uint8_t *src = (const uint8_t *)(uintptr_t)buf_addr;

    /* Verify integrity of JTAG-loaded chunk in RAM before touching eMMC */
    uint32_t ram_crc = k26_crc32_compute(src, length);
    MB->result_crc32 = ram_crc;
    if (exp_crc != 0U && ram_crc != exp_crc) {
        MB->error_code = K26_EMMC_ERR_RAM_CRC_MISMATCH;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    MB->progress_bytes = 0U;
    const uint32_t full_blocks = length / K26_EMMC_BLOCK_SIZE;
    const uint32_t tail_bytes  = length % K26_EMMC_BLOCK_SIZE;

    uint32_t blk_done = 0U;
    while (blk_done < full_blocks) {
        uint32_t chunk_blks = full_blocks - blk_done;
        if (chunk_blks > 128U) {
            chunk_blks = 128U;
        }
        int rc = emmc_write_blocks(&g_emmc_info,
                                   start_lba + blk_done,
                                   chunk_blks,
                                   src + ((size_t)blk_done * K26_EMMC_BLOCK_SIZE));
        if (rc != K26_EMMC_ERR_NONE) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_EMMC_ST_ERROR;
            return;
        }
        blk_done += chunk_blks;
        MB->progress_bytes = blk_done * K26_EMMC_BLOCK_SIZE;
    }

    if (tail_bytes > 0U) {
        const uint8_t *tail_src = src + ((size_t)full_blocks * K26_EMMC_BLOCK_SIZE);
        for (uint32_t i = 0U; i < tail_bytes; ++i) {
            g_tail_sector[i] = tail_src[i];
        }
        for (uint32_t i = tail_bytes; i < K26_EMMC_BLOCK_SIZE; ++i) {
            g_tail_sector[i] = 0x00U;
        }
        int rc = emmc_write_blocks(&g_emmc_info, start_lba + full_blocks, 1U, g_tail_sector);
        if (rc != K26_EMMC_ERR_NONE) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_EMMC_ST_ERROR;
            return;
        }
        MB->progress_bytes = length;
    }

    MB->error_code = K26_EMMC_ERR_NONE;
    MB->status = K26_EMMC_ST_OK;
}

static void handle_verify(void)
{
    if (!g_initialized) {
        MB->error_code = K26_EMMC_ERR_NOT_INITIALIZED;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    uint32_t start_lba = MB->start_lba;
    uint32_t length    = MB->length;
    if (length == 0U) {
        MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    const uint32_t total_blocks = (length + K26_EMMC_BLOCK_SIZE - 1U) / K26_EMMC_BLOCK_SIZE;
    if (start_lba >= g_emmc_info.sector_count || total_blocks > (g_emmc_info.sector_count - start_lba)) {
        MB->error_code = K26_EMMC_ERR_OUT_OF_RANGE;
        MB->status = K26_EMMC_ST_ERROR;
        return;
    }

    MB->progress_bytes = 0U;
    uint32_t crc = k26_crc32_init();
    uint32_t done_bytes = 0U;
    uint32_t cur_lba = start_lba;

    while (done_bytes < length) {
        uint32_t rem_bytes = length - done_bytes;
        uint32_t req_blks = (rem_bytes + K26_EMMC_BLOCK_SIZE - 1U) / K26_EMMC_BLOCK_SIZE;
        if (req_blks > 16U) {
            req_blks = 16U;
        }

        int rc = emmc_read_blocks(&g_emmc_info, cur_lba, req_blks, g_verify_buf);
        if (rc != K26_EMMC_ERR_NONE) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_EMMC_ST_ERROR;
            return;
        }

        uint32_t take_bytes = req_blks * K26_EMMC_BLOCK_SIZE;
        if (take_bytes > rem_bytes) {
            take_bytes = rem_bytes;
        }

        crc = k26_crc32_update(crc, g_verify_buf, take_bytes);
        done_bytes += take_bytes;
        cur_lba += req_blks;
        MB->progress_bytes = done_bytes;
    }

    MB->result_crc32 = k26_crc32_final(crc);
    MB->error_code = K26_EMMC_ERR_NONE;
    MB->status = K26_EMMC_ST_OK;
}

int main(void)
{
    MB->version        = K26_EMMC_MAILBOX_VERSION;
    MB->command        = K26_EMMC_CMD_NONE;
    MB->doorbell       = 0U;
    MB->status         = K26_EMMC_ST_IDLE;
    MB->error_code     = K26_EMMC_ERR_NONE;
    MB->start_lba      = 0U;
    MB->length         = 0U;
    MB->buf_addr       = K26_EMMC_DDR_STAGING_ADDR;
    MB->expected_crc32 = 0U;
    MB->result_crc32   = 0U;
    MB->progress_bytes = 0U;
    MB->cid_info       = 0U;
    MB->sector_count   = 0U;
    MB->ddr_ok         = 0U;
    MB->heartbeat      = 0U;
    MB->ext_info       = 0U;
    __asm__ volatile("dsb sy" ::: "memory");

    /* Signal ready to OpenOCD host */
    MB->magic = K26_EMMC_MAILBOX_MAGIC;
    __asm__ volatile("dsb sy" ::: "memory");

    uint32_t idle_ticks = 0U;
    for (;;) {
        if (MB->doorbell != 0U) {
            MB->status = K26_EMMC_ST_BUSY;
            MB->error_code = K26_EMMC_ERR_NONE;
            __asm__ volatile("dsb sy" ::: "memory");

            switch (MB->command) {
            case K26_EMMC_CMD_INIT:
                handle_init();
                break;
            case K26_EMMC_CMD_ERASE:
                handle_erase();
                break;
            case K26_EMMC_CMD_PROGRAM:
                handle_program();
                break;
            case K26_EMMC_CMD_VERIFY:
                handle_verify();
                break;
            default:
                MB->error_code = K26_EMMC_ERR_UNKNOWN_CMD;
                MB->status = K26_EMMC_ST_ERROR;
                break;
            }

            __asm__ volatile("dsb sy" ::: "memory");
            MB->doorbell = 0U;
            __asm__ volatile("dsb sy" ::: "memory");
        } else {
            if ((++idle_ticks & 0xFFFFU) == 0U) {
                MB->heartbeat = MB->heartbeat + 1U;
            }
        }
    }
}
