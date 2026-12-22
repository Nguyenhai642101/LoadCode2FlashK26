#include "mailbox.h"
#include "gqspi.h"
#include "qspi_nor.h"
#include "crc32.h"

static K26FlashMailbox *const MB = (K26FlashMailbox *)(uintptr_t)K26_MAILBOX_ADDR;

static QspiFlashInfo g_flash_info;
static int g_initialized = 0;

/* Scratch buffer in OCM/BSS for QSPI readback CRC32 verification */
static uint8_t g_verify_buf[4096];

static uint32_t test_ddr_staging(void)
{
    volatile uint32_t *ddr = (volatile uint32_t *)(uintptr_t)K26_DDR_STAGING_ADDR;
    const uint32_t pat0 = 0xA55A1234U;
    const uint32_t pat1 = 0x5AA5FEDCU;
    const uint32_t pat2 = 0xDEADBEEFU;
    const uint32_t pat3 = 0x4B323654U;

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
    MB->jedec_id = 0U;
    MB->flash_size = 0U;
    MB->ddr_ok = test_ddr_staging();

    int rc = gqspi_init();
    if (rc != 0) {
        MB->error_code = (uint32_t)rc;
        MB->status = K26_ST_ERROR;
        return;
    }

    rc = qspi_nor_probe(&g_flash_info);
    if (rc != 0) {
        MB->error_code = (uint32_t)rc;
        MB->status = K26_ST_ERROR;
        return;
    }

    g_initialized = 1;
    MB->jedec_id   = g_flash_info.jedec_id;
    MB->flash_size = g_flash_info.size_bytes;
    MB->error_code = K26_ERR_NONE;
    MB->status     = K26_ST_OK;
}

static void handle_erase(void)
{
    if (!g_initialized) {
        MB->error_code = K26_ERR_NOT_INITIALIZED;
        MB->status = K26_ST_ERROR;
        return;
    }

    uint32_t offset = MB->flash_offset;
    uint32_t length = MB->length;

    if ((offset % K26_QSPI_SECTOR_SIZE) != 0U) {
        MB->error_code = K26_ERR_UNALIGNED_ERASE;
        MB->status = K26_ST_ERROR;
        return;
    }

    if (length == 0U || offset > g_flash_info.size_bytes ||
        length > (g_flash_info.size_bytes - offset)) {
        MB->error_code = K26_ERR_OUT_OF_RANGE;
        MB->status = K26_ST_ERROR;
        return;
    }

    /* Round up erase length to 64 KB sector boundary (overflow-safe) */
    uint32_t aligned_len = (length + K26_QSPI_SECTOR_SIZE - 1U) & ~(K26_QSPI_SECTOR_SIZE - 1U);
    if (aligned_len == 0U || aligned_len > (g_flash_info.size_bytes - offset)) {
        MB->error_code = K26_ERR_OUT_OF_RANGE;
        MB->status = K26_ST_ERROR;
        return;
    }

    /* Ensure Block Protection is unlocked before erasing sectors */
    {
        int bp_rc = qspi_nor_unlock_bp(&g_flash_info);
        if (bp_rc != 0) {
            MB->error_code = (uint32_t)bp_rc;
            MB->status = K26_ST_ERROR;
            return;
        }
    }

    MB->progress_bytes = 0U;
    for (uint32_t done = 0U; done < aligned_len; done += K26_QSPI_SECTOR_SIZE) {
        int rc = qspi_nor_erase_64k(&g_flash_info, offset + done);
        if (rc != 0) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_ST_ERROR;
            return;
        }
        MB->progress_bytes = done + K26_QSPI_SECTOR_SIZE;
    }

    MB->error_code = K26_ERR_NONE;
    MB->status = K26_ST_OK;
}

static void handle_program(void)
{
    if (!g_initialized) {
        MB->error_code = K26_ERR_NOT_INITIALIZED;
        MB->status = K26_ST_ERROR;
        return;
    }

    uint32_t offset   = MB->flash_offset;
    uint32_t length   = MB->length;
    uint32_t buf_addr = MB->buf_addr;
    uint32_t exp_crc  = MB->expected_crc32;

    if (length == 0U || offset > g_flash_info.size_bytes ||
        length > (g_flash_info.size_bytes - offset)) {
        MB->error_code = K26_ERR_OUT_OF_RANGE;
        MB->status = K26_ST_ERROR;
        return;
    }

    const uint8_t *src = (const uint8_t *)(uintptr_t)buf_addr;

    /* Verify integrity of JTAG-loaded chunk in RAM before touching flash */
    uint32_t ram_crc = k26_crc32_compute(src, length);
    MB->result_crc32 = ram_crc;
    if (exp_crc != 0U && ram_crc != exp_crc) {
        MB->error_code = K26_ERR_RAM_CRC_MISMATCH;
        MB->status = K26_ST_ERROR;
        return;
    }

    MB->progress_bytes = 0U;
    uint32_t written = 0U;
    while (written < length) {
        uint32_t curr_addr = offset + written;
        uint32_t page_rem = K26_QSPI_PAGE_SIZE - (curr_addr % K26_QSPI_PAGE_SIZE);
        uint32_t chunk = length - written;
        if (chunk > page_rem) {
            chunk = page_rem;
        }

        int rc = qspi_nor_program_page(&g_flash_info, curr_addr, src + written, chunk);
        if (rc != 0) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_ST_ERROR;
            return;
        }
        written += chunk;
        MB->progress_bytes = written;
    }

    MB->error_code = K26_ERR_NONE;
    MB->status = K26_ST_OK;
}

static void handle_verify(void)
{
    if (!g_initialized) {
        MB->error_code = K26_ERR_NOT_INITIALIZED;
        MB->status = K26_ST_ERROR;
        return;
    }

    uint32_t offset = MB->flash_offset;
    uint32_t length = MB->length;
    if (length == 0U || offset > g_flash_info.size_bytes ||
        length > (g_flash_info.size_bytes - offset)) {
        MB->error_code = K26_ERR_OUT_OF_RANGE;
        MB->status = K26_ST_ERROR;
        return;
    }

    MB->progress_bytes = 0U;
    uint32_t crc = k26_crc32_init();
    uint32_t done = 0U;

    while (done < length) {
        uint32_t chunk = length - done;
        if (chunk > sizeof(g_verify_buf)) {
            chunk = (uint32_t)sizeof(g_verify_buf);
        }

        int rc = qspi_nor_read(offset + done, g_verify_buf, chunk);
        if (rc != 0) {
            MB->error_code = (uint32_t)rc;
            MB->status = K26_ST_ERROR;
            return;
        }

        crc = k26_crc32_update(crc, g_verify_buf, chunk);
        done += chunk;
        MB->progress_bytes = done;
    }

    MB->result_crc32 = k26_crc32_final(crc);
    MB->error_code = K26_ERR_NONE;
    MB->status = K26_ST_OK;
}

int main(void)
{
    /* Initialize mailbox cleanly */
    MB->version        = K26_MAILBOX_VERSION;
    MB->command        = K26_CMD_NONE;
    MB->doorbell       = 0U;
    MB->status         = K26_ST_IDLE;
    MB->error_code     = K26_ERR_NONE;
    MB->flash_offset   = 0U;
    MB->length         = 0U;
    MB->buf_addr       = K26_DDR_STAGING_ADDR;
    MB->expected_crc32 = 0U;
    MB->result_crc32   = 0U;
    MB->progress_bytes = 0U;
    MB->jedec_id       = 0U;
    MB->flash_size     = 0U;
    MB->ddr_ok         = 0U;
    MB->heartbeat      = 0U;
    __asm__ volatile("dsb sy" ::: "memory");

    /* Signal ready to OpenOCD host */
    MB->magic = K26_MAILBOX_MAGIC;
    __asm__ volatile("dsb sy" ::: "memory");

    uint32_t idle_ticks = 0U;
    for (;;) {
        if (MB->doorbell != 0U) {
            MB->status = K26_ST_BUSY;
            MB->error_code = K26_ERR_NONE;
            __asm__ volatile("dsb sy" ::: "memory");

            switch (MB->command) {
            case K26_CMD_INIT:
                handle_init();
                break;
            case K26_CMD_ERASE:
                handle_erase();
                break;
            case K26_CMD_PROGRAM:
                handle_program();
                break;
            case K26_CMD_VERIFY:
                handle_verify();
                break;
            default:
                MB->error_code = K26_ERR_UNKNOWN_CMD;
                MB->status = K26_ST_ERROR;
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
