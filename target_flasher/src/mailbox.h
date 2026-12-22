#ifndef K26_FLASH_MAILBOX_H
#define K26_FLASH_MAILBOX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed OCM Mailbox Address (uncached on target, AXI-accessible from OpenOCD) */
#define K26_MAILBOX_ADDR          0xFFFE0000U
#define K26_MAILBOX_MAGIC         0x4B323646U  /* "K26F" */
#define K26_MAILBOX_VERSION       1U

/* Staging buffer addresses */
#define K26_DDR_STAGING_ADDR      0x02000000U
#define K26_DDR_CHUNK_SIZE        (512U * 1024U)   /* 512 KB per JTAG chunk */
#define K26_OCM_FALLBACK_ADDR     0xFFFE1000U
#define K26_OCM_CHUNK_SIZE        (64U * 1024U)    /* 64 KB if DDR unavailable */

/* Flash geometry defaults for K26 SOM onboard 512 Mb QSPI (MT25QU512/MT25QL512) */
#define K26_QSPI_SECTOR_SIZE      (64U * 1024U)
#define K26_QSPI_PAGE_SIZE        256U
#define K26_QSPI_MAX_SIZE         (64U * 1024U * 1024U)

/* Commands written by host into FlashMailbox.command */
enum K26FlashCommand {
    K26_CMD_NONE    = 0U,
    K26_CMD_INIT    = 1U,  /* Init GQSPI, probe JEDEC ID, test DDR buffer */
    K26_CMD_ERASE   = 2U,  /* Erase [flash_offset .. flash_offset + length) in 64KB sectors */
    K26_CMD_PROGRAM = 3U,  /* Check RAM CRC32, program length bytes from buf_addr to flash_offset */
    K26_CMD_VERIFY  = 4U   /* Read length bytes from flash_offset, write CRC32 into result_crc32 */
};

/* Status written by target into FlashMailbox.status */
enum K26FlashStatus {
    K26_ST_IDLE     = 0U,
    K26_ST_BUSY     = 1U,
    K26_ST_OK       = 2U,
    K26_ST_ERROR    = 3U
};

/* Error codes written into FlashMailbox.error_code */
enum K26FlashError {
    K26_ERR_NONE            = 0U,
    K26_ERR_UNKNOWN_CMD     = 1U,
    K26_ERR_BAD_JEDEC       = 2U,
    K26_ERR_OUT_OF_RANGE    = 3U,
    K26_ERR_UNALIGNED_ERASE = 4U,
    K26_ERR_RAM_CRC_MISMATCH= 5U,
    K26_ERR_ERASE_TIMEOUT   = 6U,
    K26_ERR_ERASE_FSR_FAIL  = 7U,
    K26_ERR_PROG_TIMEOUT    = 8U,
    K26_ERR_PROG_FSR_FAIL   = 9U,
    K26_ERR_GQSPI_TIMEOUT   = 10U,
    K26_ERR_NOT_INITIALIZED = 11U,
    K26_ERR_BP_UNLOCK_FAIL  = 12U
};

/*
 * Word offsets from K26_MAILBOX_ADDR (each field is a 32-bit little-endian word).
 * Host reads/writes via OpenOCD mrd/mww on uscale.axi.
 */
#define K26_MB_OFF_MAGIC          0x00U
#define K26_MB_OFF_VERSION        0x04U
#define K26_MB_OFF_COMMAND        0x08U
#define K26_MB_OFF_DOORBELL       0x0CU
#define K26_MB_OFF_STATUS         0x10U
#define K26_MB_OFF_ERROR_CODE     0x14U
#define K26_MB_OFF_FLASH_OFFSET   0x18U
#define K26_MB_OFF_LENGTH         0x1CU
#define K26_MB_OFF_BUF_ADDR       0x20U
#define K26_MB_OFF_EXPECTED_CRC32 0x24U
#define K26_MB_OFF_RESULT_CRC32   0x28U
#define K26_MB_OFF_PROGRESS_BYTES 0x2CU
#define K26_MB_OFF_JEDEC_ID       0x30U
#define K26_MB_OFF_FLASH_SIZE     0x34U
#define K26_MB_OFF_DDR_OK         0x38U
#define K26_MB_OFF_HEARTBEAT      0x3CU

typedef struct {
    volatile uint32_t magic;          /* 0x00 */
    volatile uint32_t version;        /* 0x04 */
    volatile uint32_t command;        /* 0x08 */
    volatile uint32_t doorbell;       /* 0x0C */
    volatile uint32_t status;         /* 0x10 */
    volatile uint32_t error_code;     /* 0x14 */
    volatile uint32_t flash_offset;   /* 0x18 */
    volatile uint32_t length;         /* 0x1C */
    volatile uint32_t buf_addr;       /* 0x20 */
    volatile uint32_t expected_crc32; /* 0x24 */
    volatile uint32_t result_crc32;   /* 0x28 */
    volatile uint32_t progress_bytes; /* 0x2C */
    volatile uint32_t jedec_id;       /* 0x30: [mfg<<16 | mem_type<<8 | cap] */
    volatile uint32_t flash_size;     /* 0x34: detected bytes (e.g. 64 MB) */
    volatile uint32_t ddr_ok;         /* 0x38: 1 if DDR staging passed R/W */
    volatile uint32_t heartbeat;      /* 0x3C: incremented while idle loop runs */
} K26FlashMailbox;

#ifdef __cplusplus
}
#endif

#endif /* K26_FLASH_MAILBOX_H */
