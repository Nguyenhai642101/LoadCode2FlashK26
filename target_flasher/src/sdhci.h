#ifndef K26_SDHCI_H
#define K26_SDHCI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Zynq UltraScale+ MPSoC SD0 (Arasan SDHCI 3.0) Base Address (K26 SOM eMMC MIO 13..22) */
#define ZYNQMP_SD0_BASE               0xFF160000U

/* Standard SDHCI 3.0 Register Offsets */
#define SDHCI_REG_BLK_SIZE            0x04U  /* 16-bit */
#define SDHCI_REG_BLK_CNT             0x06U  /* 16-bit */
#define SDHCI_REG_ARG                 0x08U  /* 32-bit */
#define SDHCI_REG_XFER_MODE           0x0CU  /* 16-bit */
#define SDHCI_REG_CMD                 0x0EU  /* 16-bit */
#define SDHCI_REG_RESP0               0x10U  /* 32-bit */
#define SDHCI_REG_RESP1               0x14U  /* 32-bit */
#define SDHCI_REG_RESP2               0x18U  /* 32-bit */
#define SDHCI_REG_RESP3               0x1CU  /* 32-bit */
#define SDHCI_REG_BUF_DATA            0x20U  /* 32-bit PIO data port */
#define SDHCI_REG_PRESENT_STATE       0x24U  /* 32-bit */
#define SDHCI_REG_HOST_CTRL1          0x28U  /* 8-bit */
#define SDHCI_REG_PWR_CTRL            0x29U  /* 8-bit */
#define SDHCI_REG_CLK_CTRL            0x2CU  /* 16-bit */
#define SDHCI_REG_TIMEOUT_CTRL        0x2EU  /* 8-bit */
#define SDHCI_REG_SW_RST              0x2FU  /* 8-bit */
#define SDHCI_REG_NORM_INTR_STS       0x30U  /* 16-bit */
#define SDHCI_REG_ERR_INTR_STS        0x32U  /* 16-bit */
#define SDHCI_REG_NORM_INTR_STS_EN    0x34U  /* 16-bit */
#define SDHCI_REG_ERR_INTR_STS_EN     0x36U  /* 16-bit */
#define SDHCI_REG_NORM_INTR_SIG_EN    0x38U  /* 16-bit */
#define SDHCI_REG_ERR_INTR_SIG_EN     0x3AU  /* 16-bit */
#define SDHCI_REG_CAPS_LO             0x40U  /* 32-bit */

/* PRESENT_STATE bits */
#define SDHCI_PSR_CMD_INHIBIT         (1U << 0)
#define SDHCI_PSR_DAT_INHIBIT         (1U << 1)
#define SDHCI_PSR_DAT0_LEVEL          (1U << 20)

/* HOST_CTRL1 bits */
#define SDHCI_HCTL1_DAT_WIDTH_4BIT    (1U << 1)
#define SDHCI_HCTL1_HIGH_SPEED        (1U << 2)
#define SDHCI_HCTL1_EXT_DAT_8BIT      (1U << 5)

/* PWR_CTRL bits */
#define SDHCI_PWR_BUS_ON              (1U << 0)
#define SDHCI_PWR_VOLT_1_8V           (5U << 1)  /* 0x0A -> 0x0B with BUS_ON */

/* CLK_CTRL bits */
#define SDHCI_CLK_INT_EN              (1U << 0)
#define SDHCI_CLK_INT_STABLE          (1U << 1)
#define SDHCI_CLK_SD_EN               (1U << 2)

/* SW_RST bits */
#define SDHCI_RST_ALL                 (1U << 0)
#define SDHCI_RST_CMD                 (1U << 1)
#define SDHCI_RST_DAT                 (1U << 2)

/* XFER_MODE bits */
#define SDHCI_XFER_BLK_CNT_EN         (1U << 1)
#define SDHCI_XFER_AUTO_CMD12         (1U << 2)
#define SDHCI_XFER_DATA_READ          (1U << 4)
#define SDHCI_XFER_MULTI_BLK          (1U << 5)

/* CMD register bits */
#define SDHCI_CMD_RESP_NONE           0x00U
#define SDHCI_CMD_RESP_136            0x01U
#define SDHCI_CMD_RESP_48             0x02U
#define SDHCI_CMD_RESP_48_BUSY        0x03U
#define SDHCI_CMD_CRC_CHK_EN          (1U << 3)
#define SDHCI_CMD_IDX_CHK_EN          (1U << 4)
#define SDHCI_CMD_DATA_PRESENT        (1U << 5)

/* NORM_INTR_STS bits */
#define SDHCI_INT_CMD_COMPLETE        (1U << 0)
#define SDHCI_INT_XFER_COMPLETE       (1U << 1)
#define SDHCI_INT_BUF_WR_RDY          (1U << 4)
#define SDHCI_INT_BUF_RD_RDY          (1U << 5)
#define SDHCI_INT_ERR_SUMMARY         (1U << 15)

/* ERR_INTR_STS bits */
#define SDHCI_ERR_CMD_TIMEOUT         (1U << 0)
#define SDHCI_ERR_CMD_CRC             (1U << 1)
#define SDHCI_ERR_CMD_END_BIT         (1U << 2)
#define SDHCI_ERR_CMD_INDEX           (1U << 3)
#define SDHCI_ERR_DATA_TIMEOUT        (1U << 4)
#define SDHCI_ERR_DATA_CRC            (1U << 5)
#define SDHCI_ERR_DATA_END_BIT        (1U << 6)
#define SDHCI_ERR_AUTO_CMD12          (1U << 8)

/* Response format flags for sdhci_send_cmd */
#define SDHCI_RESP_NONE               0U
#define SDHCI_RESP_R1                 (SDHCI_CMD_RESP_48 | SDHCI_CMD_CRC_CHK_EN | SDHCI_CMD_IDX_CHK_EN)
#define SDHCI_RESP_R1B                (SDHCI_CMD_RESP_48_BUSY | SDHCI_CMD_CRC_CHK_EN | SDHCI_CMD_IDX_CHK_EN)
#define SDHCI_RESP_R2                 (SDHCI_CMD_RESP_136 | SDHCI_CMD_CRC_CHK_EN)
#define SDHCI_RESP_R3                 (SDHCI_CMD_RESP_48)

typedef struct {
    uint8_t cmd_index;
    uint8_t resp_flags;
    uint32_t arg;
    uint16_t block_size;
    uint16_t block_count;
    uint8_t is_read;       /* 1 = read into data_in, 0 = write from data_out */
    uint8_t use_auto_cmd12;
    uint8_t *data_in;
    const uint8_t *data_out;
} SdhciCmd;

/* Initialize SD0 Arasan SDHCI 3.0 controller at 1.8V, 400 kHz, 1-bit bus */
int sdhci_init(uint32_t *out_base_clk_mhz);

/* Set SD clock to target_khz (e.g. 400 or 25000); returns 0 on success */
int sdhci_set_clock(uint32_t target_khz, uint32_t *out_actual_khz);

/* Configure data bus width: 1, 4, or 8 bits */
void sdhci_set_bus_width(uint8_t width_bits);

/* Execute SD/eMMC command with optional PIO multi-block data phase */
int sdhci_send_cmd(const SdhciCmd *cmd, uint32_t resp[4]);

#ifdef K26_HOST_TEST
typedef uint32_t (*SdhciMmioRead32Fn)(uint32_t offset);
typedef void     (*SdhciMmioWrite32Fn)(uint32_t offset, uint32_t val);
typedef uint16_t (*SdhciMmioRead16Fn)(uint32_t offset);
typedef void     (*SdhciMmioWrite16Fn)(uint32_t offset, uint16_t val);
typedef uint8_t  (*SdhciMmioRead8Fn)(uint32_t offset);
typedef void     (*SdhciMmioWrite8Fn)(uint32_t offset, uint8_t val);

void sdhci_set_host_mmio(SdhciMmioRead32Fn rd32, SdhciMmioWrite32Fn wr32,
                         SdhciMmioRead16Fn rd16, SdhciMmioWrite16Fn wr16,
                         SdhciMmioRead8Fn  rd8,  SdhciMmioWrite8Fn  wr8);
#endif

#ifdef __cplusplus
}
#endif

#endif /* K26_SDHCI_H */
