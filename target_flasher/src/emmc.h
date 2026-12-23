#ifndef K26_EMMC_H
#define K26_EMMC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t sector_count;      /* Total 512-byte sectors in User Data Area (EXT_CSD[215:212]) */
    uint32_t cid_info;          /* [MID<<24 | PNM[0]<<16 | PNM[1]<<8 | PNM[2]] */
    uint8_t  mid;               /* Manufacturer ID */
    char     pnm[7];            /* 6-char Product Name + NUL */
    uint8_t  ext_csd_rev;       /* EXT_CSD[192] */
    uint8_t  part_cfg_before;   /* EXT_CSD[179] before auto-clear */
    uint8_t  part_cfg_after;    /* EXT_CSD[179] after auto-clear (expected 0x00) */
    uint8_t  part_cfg_cleared;  /* 1 if EXT_CSD[179] was cleared from non-zero to 0x00 */
    uint8_t  user_wp;           /* EXT_CSD[171] */
    uint8_t  bus_width;         /* Active data bus width: 8, 4, or 1 */
    uint8_t  clk_mhz;           /* Active SD clock in MHz */
} EmmcInfo;

/* Initialize SD0 + JEDEC eMMC 5.1, check WP, auto-clear EXT_CSD[179]=0x00, switch 8-bit 25 MHz */
int emmc_init(EmmcInfo *info);

/* Write block_count 512-byte blocks starting at start_lba */
int emmc_write_blocks(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count, const uint8_t *buf);

/* Read block_count 512-byte blocks starting at start_lba */
int emmc_read_blocks(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count, uint8_t *buf);

/* Erase [start_lba .. start_lba + block_count) via CMD35/36/38 + zero MBR/VBR headers if covered */
int emmc_erase_range(const EmmcInfo *info, uint32_t start_lba, uint32_t block_count);

#ifdef __cplusplus
}
#endif

#endif /* K26_EMMC_H */
