#include "sdhci.h"
#include "mailbox_emmc.h"

#define SDHCI_POLL_LIMIT 5000000U

static uint32_t g_base_clk_khz = 200000U; /* Default 200 MHz ZynqMP SD0 clock */

#ifdef K26_HOST_TEST
static SdhciMmioRead32Fn  g_host_rd32 = NULL;
static SdhciMmioWrite32Fn g_host_wr32 = NULL;
static SdhciMmioRead16Fn  g_host_rd16 = NULL;
static SdhciMmioWrite16Fn g_host_wr16 = NULL;
static SdhciMmioRead8Fn   g_host_rd8  = NULL;
static SdhciMmioWrite8Fn  g_host_wr8  = NULL;

void sdhci_set_host_mmio(SdhciMmioRead32Fn rd32, SdhciMmioWrite32Fn wr32,
                         SdhciMmioRead16Fn rd16, SdhciMmioWrite16Fn wr16,
                         SdhciMmioRead8Fn  rd8,  SdhciMmioWrite8Fn  wr8)
{
    g_host_rd32 = rd32;
    g_host_wr32 = wr32;
    g_host_rd16 = rd16;
    g_host_wr16 = wr16;
    g_host_rd8  = rd8;
    g_host_wr8  = wr8;
}

static inline uint32_t sd_rd32(uint32_t off) { return g_host_rd32 ? g_host_rd32(off) : 0U; }
static inline void     sd_wr32(uint32_t off, uint32_t v) { if (g_host_wr32) g_host_wr32(off, v); }
static inline uint16_t sd_rd16(uint32_t off) { return g_host_rd16 ? g_host_rd16(off) : 0U; }
static inline void     sd_wr16(uint32_t off, uint16_t v) { if (g_host_wr16) g_host_wr16(off, v); }
static inline uint8_t  sd_rd8(uint32_t off)  { return g_host_rd8  ? g_host_rd8(off)  : 0U; }
static inline void     sd_wr8(uint32_t off, uint8_t v)   { if (g_host_wr8)  g_host_wr8(off, v); }
#else
static inline uint32_t sd_rd32(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off);
}
static inline void sd_wr32(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off) = v;
}
static inline uint16_t sd_rd16(uint32_t off)
{
    return *(volatile uint16_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off);
}
static inline void sd_wr16(uint32_t off, uint16_t v)
{
    *(volatile uint16_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off) = v;
}
static inline uint8_t sd_rd8(uint32_t off)
{
    return *(volatile uint8_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off);
}
static inline void sd_wr8(uint32_t off, uint8_t v)
{
    *(volatile uint8_t *)(uintptr_t)(ZYNQMP_SD0_BASE + off) = v;
}
#endif

static int sdhci_reset_lines(uint8_t mask)
{
    sd_wr8(SDHCI_REG_SW_RST, mask);
    for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
        if ((sd_rd8(SDHCI_REG_SW_RST) & mask) == 0U) {
            return K26_EMMC_ERR_NONE;
        }
    }
    return K26_EMMC_ERR_SDHCI_RESET_TO;
}

static uint32_t load_le32_unaligned(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void store_le32_unaligned(uint8_t *p, uint32_t w)
{
    p[0] = (uint8_t)(w & 0xFFU);
    p[1] = (uint8_t)((w >> 8) & 0xFFU);
    p[2] = (uint8_t)((w >> 16) & 0xFFU);
    p[3] = (uint8_t)((w >> 24) & 0xFFU);
}

int sdhci_set_clock(uint32_t target_khz, uint32_t *out_actual_khz)
{
    if (target_khz == 0U) {
        target_khz = 400U;
    }

    /* Stop SD clock cleanly before changing divider */
    uint16_t clk = sd_rd16(SDHCI_REG_CLK_CTRL);
    clk &= (uint16_t)(~SDHCI_CLK_SD_EN);
    sd_wr16(SDHCI_REG_CLK_CTRL, clk);

    /* SDHCI 3.0 10-bit divided clock: F_sd = F_base / (2 * div), or F_base if div==0 */
    uint32_t div = 0U;
    uint32_t actual_khz = g_base_clk_khz;
    if (g_base_clk_khz > target_khz) {
        uint32_t denom = 2U * target_khz;
        div = (g_base_clk_khz + denom - 1U) / denom;
        if (div == 0U) {
            div = 1U;
        }
        if (div > 0x3FFU) {
            div = 0x3FFU;
        }
        actual_khz = g_base_clk_khz / (2U * div);
    }

    uint16_t clk_reg = (uint16_t)(((div & 0xFFU) << 8) |
                                  (((div >> 8) & 0x03U) << 6) |
                                  SDHCI_CLK_INT_EN);
    sd_wr16(SDHCI_REG_CLK_CTRL, clk_reg);

    int stable = 0;
    for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
        if ((sd_rd16(SDHCI_REG_CLK_CTRL) & SDHCI_CLK_INT_STABLE) != 0U) {
            stable = 1;
            break;
        }
    }
    if (!stable) {
        return K26_EMMC_ERR_SDHCI_CLK_TO;
    }

    clk_reg |= SDHCI_CLK_SD_EN;
    sd_wr16(SDHCI_REG_CLK_CTRL, clk_reg);

    if (out_actual_khz != NULL) {
        *out_actual_khz = actual_khz;
    }
    return K26_EMMC_ERR_NONE;
}

void sdhci_set_bus_width(uint8_t width_bits)
{
    uint8_t hctl = sd_rd8(SDHCI_REG_HOST_CTRL1);
    hctl &= (uint8_t)(~(SDHCI_HCTL1_EXT_DAT_8BIT | SDHCI_HCTL1_DAT_WIDTH_4BIT));
    if (width_bits == 8U) {
        hctl |= SDHCI_HCTL1_EXT_DAT_8BIT;
    } else if (width_bits == 4U) {
        hctl |= SDHCI_HCTL1_DAT_WIDTH_4BIT;
    }
    sd_wr8(SDHCI_REG_HOST_CTRL1, hctl);
}

int sdhci_init(uint32_t *out_base_clk_mhz)
{
    int rc = sdhci_reset_lines(SDHCI_RST_ALL);
    if (rc != K26_EMMC_ERR_NONE) {
        return rc;
    }

    /* Read SDHCI Capabilities Low [15:8] = Base Clock Frequency in MHz */
    uint32_t caps = sd_rd32(SDHCI_REG_CAPS_LO);
    uint32_t base_mhz = (caps >> 8) & 0xFFU;
    if (base_mhz == 0U) {
        base_mhz = 200U;
    }
    g_base_clk_khz = base_mhz * 1000U;
    if (out_base_clk_mhz != NULL) {
        *out_base_clk_mhz = base_mhz;
    }

    /* Power ON SD0 bus at 1.8V (K26 SOM onboard eMMC I/O rail) */
    sd_wr8(SDHCI_REG_PWR_CTRL, 0x00U);
    sd_wr8(SDHCI_REG_PWR_CTRL, (uint8_t)(SDHCI_PWR_VOLT_1_8V | SDHCI_PWR_BUS_ON));

    /* Maximum data timeout counter (TMCLK * 2^27) */
    sd_wr8(SDHCI_REG_TIMEOUT_CTRL, 0x0EU);

    /* Enable status flags for polling; disable IRQ signal delivery */
    sd_wr16(SDHCI_REG_NORM_INTR_SIG_EN, 0x0000U);
    sd_wr16(SDHCI_REG_ERR_INTR_SIG_EN, 0x0000U);
    sd_wr16(SDHCI_REG_NORM_INTR_STS_EN, 0x00FFU);
    sd_wr16(SDHCI_REG_ERR_INTR_STS_EN, 0x017FU);
    sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
    sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);

    /* Start in 1-bit mode at 400 kHz for JEDEC eMMC identification */
    sdhci_set_bus_width(1U);
    return sdhci_set_clock(400U, NULL);
}

static int map_err_status(uint16_t err_sts, int is_data_phase)
{
    if ((err_sts & SDHCI_ERR_CMD_TIMEOUT) != 0U) {
        return K26_EMMC_ERR_CMD_TIMEOUT;
    }
    if ((err_sts & (SDHCI_ERR_CMD_CRC | SDHCI_ERR_CMD_END_BIT | SDHCI_ERR_CMD_INDEX)) != 0U) {
        return K26_EMMC_ERR_CMD_CRC;
    }
    if ((err_sts & SDHCI_ERR_DATA_TIMEOUT) != 0U) {
        return K26_EMMC_ERR_DATA_TIMEOUT;
    }
    if ((err_sts & (SDHCI_ERR_DATA_CRC | SDHCI_ERR_DATA_END_BIT | SDHCI_ERR_AUTO_CMD12)) != 0U) {
        return K26_EMMC_ERR_DATA_CRC;
    }
    return is_data_phase ? K26_EMMC_ERR_DATA_TIMEOUT : K26_EMMC_ERR_CMD_TIMEOUT;
}

int sdhci_send_cmd(const SdhciCmd *cmd, uint32_t resp[4])
{
    if (cmd == NULL) {
        return K26_EMMC_ERR_UNKNOWN_CMD;
    }

    const int has_data = (cmd->block_count > 0U && cmd->block_size > 0U);
    const int is_r1b = ((cmd->resp_flags & 0x03U) == SDHCI_CMD_RESP_48_BUSY);

    /* Wait until CMD (and DAT if needed) lines are idle */
    uint32_t inhibit_mask = SDHCI_PSR_CMD_INHIBIT;
    if (has_data || is_r1b) {
        inhibit_mask |= SDHCI_PSR_DAT_INHIBIT;
    }

    int ready = 0;
    for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
        if ((sd_rd32(SDHCI_REG_PRESENT_STATE) & inhibit_mask) == 0U) {
            ready = 1;
            break;
        }
    }
    if (!ready) {
        (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
        return K26_EMMC_ERR_CMD_TIMEOUT;
    }

    /* Clear stale interrupt status bits */
    sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
    sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);

    uint16_t xfer_mode = 0U;
    if (has_data) {
        sd_wr16(SDHCI_REG_BLK_SIZE, (uint16_t)((7U << 12) | (cmd->block_size & 0x0FFFU)));
        sd_wr16(SDHCI_REG_BLK_CNT, cmd->block_count);
        if (cmd->is_read) {
            xfer_mode |= SDHCI_XFER_DATA_READ;
        }
        if (cmd->block_count > 1U) {
            xfer_mode |= (uint16_t)(SDHCI_XFER_MULTI_BLK | SDHCI_XFER_BLK_CNT_EN);
            if (cmd->use_auto_cmd12) {
                xfer_mode |= SDHCI_XFER_AUTO_CMD12;
            }
        }
    }
    sd_wr16(SDHCI_REG_XFER_MODE, xfer_mode);
    sd_wr32(SDHCI_REG_ARG, cmd->arg);

    uint16_t cmd_reg = (uint16_t)((((uint16_t)cmd->cmd_index & 0x3FU) << 8) |
                                  ((uint16_t)cmd->resp_flags & 0x1FU));
    if (has_data) {
        cmd_reg |= SDHCI_CMD_DATA_PRESENT;
    }
    sd_wr16(SDHCI_REG_CMD, cmd_reg);

    /* Wait for Command Complete */
    int cmd_done = 0;
    for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
        uint16_t sts = sd_rd16(SDHCI_REG_NORM_INTR_STS);
        if ((sts & SDHCI_INT_ERR_SUMMARY) != 0U) {
            uint16_t errs = sd_rd16(SDHCI_REG_ERR_INTR_STS);
            sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
            sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);
            (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
            return map_err_status(errs, 0);
        }
        if ((sts & SDHCI_INT_CMD_COMPLETE) != 0U) {
            sd_wr16(SDHCI_REG_NORM_INTR_STS, SDHCI_INT_CMD_COMPLETE);
            cmd_done = 1;
            break;
        }
    }
    if (!cmd_done) {
        (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
        return K26_EMMC_ERR_CMD_TIMEOUT;
    }

    if (resp != NULL) {
        resp[0] = sd_rd32(SDHCI_REG_RESP0);
        resp[1] = sd_rd32(SDHCI_REG_RESP1);
        resp[2] = sd_rd32(SDHCI_REG_RESP2);
        resp[3] = sd_rd32(SDHCI_REG_RESP3);
    }

    /* PIO Data Phase (32-bit BUF_DATA port — strict-align & MMU-off safe) */
    if (has_data) {
        const uint16_t rdy_bit = cmd->is_read ? SDHCI_INT_BUF_RD_RDY : SDHCI_INT_BUF_WR_RDY;
        const uint32_t words_per_blk = (uint32_t)cmd->block_size / 4U;

        for (uint16_t blk = 0U; blk < cmd->block_count; ++blk) {
            int buf_ready = 0;
            for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
                uint16_t sts = sd_rd16(SDHCI_REG_NORM_INTR_STS);
                if ((sts & SDHCI_INT_ERR_SUMMARY) != 0U) {
                    uint16_t errs = sd_rd16(SDHCI_REG_ERR_INTR_STS);
                    sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
                    sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);
                    (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
                    return map_err_status(errs, 1);
                }
                if ((sts & rdy_bit) != 0U) {
                    sd_wr16(SDHCI_REG_NORM_INTR_STS, rdy_bit);
                    buf_ready = 1;
                    break;
                }
            }
            if (!buf_ready) {
                (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
                return K26_EMMC_ERR_DATA_TIMEOUT;
            }

            const size_t blk_off = (size_t)blk * (size_t)cmd->block_size;
            if (cmd->is_read) {
                uint8_t *dst = cmd->data_in + blk_off;
                for (uint32_t w = 0U; w < words_per_blk; ++w) {
                    uint32_t val = sd_rd32(SDHCI_REG_BUF_DATA);
                    store_le32_unaligned(dst + (w * 4U), val);
                }
            } else {
                const uint8_t *src = cmd->data_out + blk_off;
                for (uint32_t w = 0U; w < words_per_blk; ++w) {
                    uint32_t val = load_le32_unaligned(src + (w * 4U));
                    sd_wr32(SDHCI_REG_BUF_DATA, val);
                }
            }
        }

        /* Wait for Transfer Complete */
        int xfer_done = 0;
        for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
            uint16_t sts = sd_rd16(SDHCI_REG_NORM_INTR_STS);
            if ((sts & SDHCI_INT_ERR_SUMMARY) != 0U) {
                uint16_t errs = sd_rd16(SDHCI_REG_ERR_INTR_STS);
                sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
                sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);
                (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
                return map_err_status(errs, 1);
            }
            if ((sts & SDHCI_INT_XFER_COMPLETE) != 0U) {
                sd_wr16(SDHCI_REG_NORM_INTR_STS, SDHCI_INT_XFER_COMPLETE);
                xfer_done = 1;
                break;
            }
        }
        if (!xfer_done) {
            (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
            return K26_EMMC_ERR_DATA_TIMEOUT;
        }
    } else if (is_r1b) {
        /* Wait for R1b busy release (Transfer Complete or DAT0 high) */
        int busy_done = 0;
        for (uint32_t i = 0U; i < SDHCI_POLL_LIMIT; ++i) {
            uint16_t sts = sd_rd16(SDHCI_REG_NORM_INTR_STS);
            if ((sts & SDHCI_INT_ERR_SUMMARY) != 0U) {
                uint16_t errs = sd_rd16(SDHCI_REG_ERR_INTR_STS);
                sd_wr16(SDHCI_REG_NORM_INTR_STS, 0xFFFFU);
                sd_wr16(SDHCI_REG_ERR_INTR_STS, 0xFFFFU);
                (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
                return map_err_status(errs, 1);
            }
            if ((sts & SDHCI_INT_XFER_COMPLETE) != 0U) {
                sd_wr16(SDHCI_REG_NORM_INTR_STS, SDHCI_INT_XFER_COMPLETE);
                busy_done = 1;
                break;
            }
            if ((sd_rd32(SDHCI_REG_PRESENT_STATE) & SDHCI_PSR_DAT0_LEVEL) != 0U &&
                (sd_rd32(SDHCI_REG_PRESENT_STATE) & SDHCI_PSR_DAT_INHIBIT) == 0U) {
                busy_done = 1;
                break;
            }
        }
        if (!busy_done) {
            (void)sdhci_reset_lines((uint8_t)(SDHCI_RST_CMD | SDHCI_RST_DAT));
            return K26_EMMC_ERR_DATA_TIMEOUT;
        }
    }

    return K26_EMMC_ERR_NONE;
}
