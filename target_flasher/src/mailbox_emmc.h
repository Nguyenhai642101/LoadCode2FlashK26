#ifndef K26_EMMC_MAILBOX_H
#define K26_EMMC_MAILBOX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fixed OCM Mailbox Address (shared address with QSPI flasher; distinguished by magic) */
#define K26_EMMC_MAILBOX_ADDR          0xFFFE0000U
#define K26_EMMC_MAILBOX_MAGIC         0x4B323645U  /* "K26E" */
#define K26_EMMC_MAILBOX_VERSION       2U

/* Staging buffer addresses (identical to QSPI flasher) */
#define K26_EMMC_DDR_STAGING_ADDR      0x02000000U
#define K26_EMMC_DDR_CHUNK_SIZE        (512U * 1024U)   /* 512 KB per JTAG chunk */
#define K26_EMMC_OCM_FALLBACK_ADDR     0xFFFE1000U
#define K26_EMMC_OCM_CHUNK_SIZE        (64U * 1024U)    /* 64 KB if DDR unavailable */

/* JEDEC eMMC 5.1 User Data Area block size */
#define K26_EMMC_BLOCK_SIZE            512U

/* Commands written by host into K26EmmcMailbox.command */
enum K26EmmcCommand {
    K26_EMMC_CMD_NONE    = 0U,
    K26_EMMC_CMD_INIT    = 1U,  /* Init SD0 1.8V 8-bit, probe eMMC, clear EXT_CSD[179], test DDR */
    K26_EMMC_CMD_ERASE   = 2U,  /* Erase [start_lba .. start_lba + length) sectors (length=0 -> full user area) */
    K26_EMMC_CMD_PROGRAM = 3U,  /* Verify RAM CRC32, write ceil(length/512) blocks to start_lba */
    K26_EMMC_CMD_VERIFY  = 4U   /* Read length bytes from start_lba, write IEEE CRC32 into result_crc32 */
};

/* Status written by target into K26EmmcMailbox.status (matches QSPI status values) */
enum K26EmmcStatus {
    K26_EMMC_ST_IDLE     = 0U,
    K26_EMMC_ST_BUSY     = 1U,
    K26_EMMC_ST_OK       = 2U,
    K26_EMMC_ST_ERROR    = 3U
};

/* Error codes written into K26EmmcMailbox.error_code */
enum K26EmmcError {
    K26_EMMC_ERR_NONE            = 0U,
    K26_EMMC_ERR_UNKNOWN_CMD     = 1U,
    K26_EMMC_ERR_NOT_INITIALIZED = 2U,
    K26_EMMC_ERR_OUT_OF_RANGE    = 3U,
    K26_EMMC_ERR_RAM_CRC_MISMATCH= 4U,
    K26_EMMC_ERR_SDHCI_RESET_TO  = 5U,
    K26_EMMC_ERR_SDHCI_CLK_TO    = 6U,
    K26_EMMC_ERR_CMD_TIMEOUT     = 7U,
    K26_EMMC_ERR_CMD_CRC         = 8U,
    K26_EMMC_ERR_DATA_TIMEOUT    = 9U,
    K26_EMMC_ERR_DATA_CRC        = 10U,
    K26_EMMC_ERR_OCR_TIMEOUT     = 11U,
    K26_EMMC_ERR_EXT_CSD_FAIL    = 12U,
    K26_EMMC_ERR_PART_CFG_FAIL   = 13U,
    K26_EMMC_ERR_BUS_WIDTH_FAIL  = 14U,
    K26_EMMC_ERR_WP_LOCKED       = 15U,
    K26_EMMC_ERR_CARD_STATUS     = 16U,
    K26_EMMC_ERR_ERASE_FAIL      = 17U
};

/* Word offsets from K26_EMMC_MAILBOX_ADDR (32-bit little-endian words via AXI) */
#define K26_EMB_OFF_MAGIC          0x00U
#define K26_EMB_OFF_VERSION        0x04U
#define K26_EMB_OFF_COMMAND        0x08U
#define K26_EMB_OFF_DOORBELL       0x0CU
#define K26_EMB_OFF_STATUS         0x10U
#define K26_EMB_OFF_ERROR_CODE     0x14U
#define K26_EMB_OFF_START_LBA      0x18U
#define K26_EMB_OFF_LENGTH         0x1CU
#define K26_EMB_OFF_BUF_ADDR       0x20U
#define K26_EMB_OFF_EXPECTED_CRC32 0x24U
#define K26_EMB_OFF_RESULT_CRC32   0x28U
#define K26_EMB_OFF_PROGRESS_BYTES 0x2CU
#define K26_EMB_OFF_CID_INFO       0x30U
#define K26_EMB_OFF_SECTOR_COUNT   0x34U
#define K26_EMB_OFF_DDR_OK         0x38U
#define K26_EMB_OFF_HEARTBEAT      0x3CU
#define K26_EMB_OFF_EXT_INFO       0x40U

typedef struct {
    volatile uint32_t magic;          /* 0x00: 0x4B323645 ("K26E") */
    volatile uint32_t version;        /* 0x04: 2 */
    volatile uint32_t command;        /* 0x08 */
    volatile uint32_t doorbell;       /* 0x0C */
    volatile uint32_t status;         /* 0x10 */
    volatile uint32_t error_code;     /* 0x14 */
    volatile uint32_t start_lba;      /* 0x18: 512-byte sector LBA */
    volatile uint32_t length;         /* 0x1C: bytes (PROG/VERIFY) or sectors (ERASE, 0=full) */
    volatile uint32_t buf_addr;       /* 0x20 */
    volatile uint32_t expected_crc32; /* 0x24 */
    volatile uint32_t result_crc32;   /* 0x28 */
    volatile uint32_t progress_bytes; /* 0x2C */
    volatile uint32_t cid_info;       /* 0x30: [MID<<24 | PNM[0]<<16 | PNM[1]<<8 | PNM[2]] */
    volatile uint32_t sector_count;   /* 0x34: total 512B sectors from EXT_CSD[215:212] */
    volatile uint32_t ddr_ok;         /* 0x38: 1 if DDR staging passed R/W */
    volatile uint32_t heartbeat;      /* 0x3C: incremented while idle loop runs */
    volatile uint32_t ext_info;       /* 0x40: [cleared<<24 | part_cfg_before<<16 | bus_width<<8 | clk_mhz] */
} K26EmmcMailbox;

#ifdef __cplusplus
}
#endif

#endif /* K26_EMMC_MAILBOX_H */
