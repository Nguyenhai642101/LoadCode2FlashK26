#include "gqspi.h"
#include "mailbox.h"

/* Zynq UltraScale+ MPSoC QSPI / GQSPI Register Map (UG1087 / xqspipsu_hw.h) */
#define LQSPI_BASE                      0xFF0F0000U
#define LQSPI_EN_REG                    (LQSPI_BASE + 0x14U)

#define GQSPI_BASE                      0xFF0F0100U
#define GQSPI_CFG_OFFSET                0x00U
#define GQSPI_ISR_OFFSET                0x04U
#define GQSPI_IER_OFFSET                0x08U
#define GQSPI_IDR_OFFSET                0x0CU
#define GQSPI_IMR_OFFSET                0x10U
#define GQSPI_EN_OFFSET                 0x14U
#define GQSPI_TXD_OFFSET                0x1CU
#define GQSPI_RXD_OFFSET                0x20U
#define GQSPI_TX_THRESH_OFFSET          0x28U
#define GQSPI_RX_THRESH_OFFSET          0x2CU
#define GQSPI_LPBK_DLY_ADJ_OFFSET       0x38U
#define GQSPI_GEN_FIFO_OFFSET           0x40U
#define GQSPI_SEL_OFFSET                0x44U
#define GQSPI_FIFO_CTRL_OFFSET          0x4CU
#define GQSPI_GF_THRESH_OFFSET          0x50U

/* GQSPI_CFG bits */
#define GQSPI_CFG_MODE_EN_IO            0x00000000U
#define GQSPI_CFG_GEN_FIFO_START_MANUAL 0x20000000U
#define GQSPI_CFG_START_GEN_FIFO        0x10000000U
#define GQSPI_CFG_WP_HOLD               0x00080000U
#define GQSPI_CFG_BAUD_DIV_16           (3U << 3)   /* Safe ~8-18 MHz SPI clock */

/* GQSPI_ISR bits (UG1087 / xqspipsu_hw.h) */
#define GQSPI_ISR_TXNOTFULL_MASK        0x00000004U
#define GQSPI_ISR_TXFULL_MASK           0x00000008U /* True full flag (63 words) */
#define GQSPI_ISR_RXNEMPTY_MASK         0x00000010U
#define GQSPI_ISR_GENFIFOEMPTY_MASK     0x00000080U
#define GQSPI_ISR_TXEMPTY_MASK          0x00000100U
#define GQSPI_ISR_GENFIFOFULL_MASK      0x00000400U

/* GQSPI_FIFO_CTRL bits */
#define GQSPI_FIFO_CTRL_RST_GEN_FIFO    0x00000001U
#define GQSPI_FIFO_CTRL_RST_TX_FIFO     0x00000002U
#define GQSPI_FIFO_CTRL_RST_RX_FIFO     0x00000004U

/* GQSPI_GEN_FIFO entry flags (UG1085 / mainline spi-zynqmp-gqspi.c) */
#define GQSPI_GENFIFO_CS_SETUP          0x00000004U
#define GQSPI_GENFIFO_CS_HOLD           0x00000003U
#define GQSPI_GENFIFO_DATA_XFER         0x00000100U
#define GQSPI_GENFIFO_MODE_SPI          0x00000400U
#define GQSPI_GENFIFO_CS_LOWER          0x00001000U
#define GQSPI_GENFIFO_BUS_LOWER         0x00004000U
#define GQSPI_GENFIFO_TX                0x00010000U
#define GQSPI_GENFIFO_RX                0x00020000U

/* Safe PIO chunk size <= 128 bytes (32 words, well below 63-word FIFO depth) */
#define GQSPI_PIO_CHUNK_MAX             128U
#define GQSPI_POLL_TIMEOUT              5000000U

#ifdef K26_HOST_TEST
static gqspi_mmio_write_fn g_host_write = NULL;
static gqspi_mmio_read_fn  g_host_read  = NULL;

void gqspi_set_host_mmio(gqspi_mmio_write_fn wfn, gqspi_mmio_read_fn rfn)
{
    g_host_write = wfn;
    g_host_read  = rfn;
}

static inline void mmio_write32(uint32_t addr, uint32_t val)
{
    if (g_host_write) {
        g_host_write(addr, val);
    }
}

static inline uint32_t mmio_read32(uint32_t addr)
{
    return g_host_read ? g_host_read(addr) : 0U;
}
#else
static inline void mmio_write32(uint32_t addr, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)addr = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline uint32_t mmio_read32(uint32_t addr)
{
    uint32_t val = *(volatile uint32_t *)(uintptr_t)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return val;
}
#endif

static inline void gqspi_write(uint32_t off, uint32_t val)
{
    mmio_write32(GQSPI_BASE + off, val);
}

static inline uint32_t gqspi_read(uint32_t off)
{
    return mmio_read32(GQSPI_BASE + off);
}

static int wait_isr_set(uint32_t mask)
{
    for (uint32_t i = 0; i < GQSPI_POLL_TIMEOUT; ++i) {
        if ((gqspi_read(GQSPI_ISR_OFFSET) & mask) == mask) {
            return 0;
        }
    }
    return K26_ERR_GQSPI_TIMEOUT;
}

static int wait_isr_clear(uint32_t mask)
{
    for (uint32_t i = 0; i < GQSPI_POLL_TIMEOUT; ++i) {
        if ((gqspi_read(GQSPI_ISR_OFFSET) & mask) == 0U) {
            return 0;
        }
    }
    return K26_ERR_GQSPI_TIMEOUT;
}

static void start_gen_fifo(void)
{
    uint32_t cfg = gqspi_read(GQSPI_CFG_OFFSET);
    gqspi_write(GQSPI_CFG_OFFSET, cfg | GQSPI_CFG_START_GEN_FIFO);
}

int gqspi_init(void)
{
    /* Disable Legacy LQSPI and GQSPI before reconfiguring */
    mmio_write32(LQSPI_EN_REG, 0U);
    gqspi_write(GQSPI_EN_OFFSET, 0U);

    /* Select GQSPI controller */
    gqspi_write(GQSPI_SEL_OFFSET, 1U);

    /* Disable all interrupts and clear sticky status bits */
    gqspi_write(GQSPI_IDR_OFFSET, 0xFFFFFFFFU);
    gqspi_write(GQSPI_ISR_OFFSET, 0xFFFFFFFFU);

    /* Reset GEN_FIFO, TX_FIFO, RX_FIFO */
    gqspi_write(GQSPI_FIFO_CTRL_OFFSET,
                GQSPI_FIFO_CTRL_RST_GEN_FIFO |
                GQSPI_FIFO_CTRL_RST_TX_FIFO  |
                GQSPI_FIFO_CTRL_RST_RX_FIFO);

    /* TX threshold = 32 words (half of 63-word FIFO), RX/GF threshold = 1 word */
    gqspi_write(GQSPI_TX_THRESH_OFFSET, 32U);
    gqspi_write(GQSPI_RX_THRESH_OFFSET, 1U);
    gqspi_write(GQSPI_GF_THRESH_OFFSET, 1U);

    /* Clear loopback delay adjustment for conservative baud rate */
    gqspi_write(GQSPI_LPBK_DLY_ADJ_OFFSET, 0U);

    /* IO Mode, Manual GenFIFO Start, WP_HOLD=1, SPI Mode 0, Baud Div /16 */
    uint32_t cfg = GQSPI_CFG_MODE_EN_IO |
                   GQSPI_CFG_GEN_FIFO_START_MANUAL |
                   GQSPI_CFG_WP_HOLD |
                   GQSPI_CFG_BAUD_DIV_16;
    gqspi_write(GQSPI_CFG_OFFSET, cfg);

    /* Enable GQSPI */
    gqspi_write(GQSPI_EN_OFFSET, 1U);

    /* Ensure CS starts de-asserted */
    return gqspi_cs_deassert();
}

int gqspi_cs_assert(void)
{
    if (wait_isr_clear(GQSPI_ISR_GENFIFOFULL_MASK) != 0) {
        return K26_ERR_GQSPI_TIMEOUT;
    }
    uint32_t entry = GQSPI_GENFIFO_MODE_SPI |
                     GQSPI_GENFIFO_CS_LOWER |
                     GQSPI_GENFIFO_BUS_LOWER |
                     GQSPI_GENFIFO_CS_SETUP;
    gqspi_write(GQSPI_GEN_FIFO_OFFSET, entry);
    start_gen_fifo();
    return wait_isr_set(GQSPI_ISR_GENFIFOEMPTY_MASK);
}

int gqspi_cs_deassert(void)
{
    if (wait_isr_clear(GQSPI_ISR_GENFIFOFULL_MASK) != 0) {
        return K26_ERR_GQSPI_TIMEOUT;
    }
    uint32_t entry = GQSPI_GENFIFO_MODE_SPI |
                     GQSPI_GENFIFO_BUS_LOWER |
                     GQSPI_GENFIFO_CS_HOLD; /* CS_LOWER = 0 -> de-assert CS */
    gqspi_write(GQSPI_GEN_FIFO_OFFSET, entry);
    start_gen_fifo();
    return wait_isr_set(GQSPI_ISR_GENFIFOEMPTY_MASK);
}

int gqspi_tx(const uint8_t *buf, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = len - offset;
        if (chunk > GQSPI_PIO_CHUNK_MAX) {
            chunk = GQSPI_PIO_CHUNK_MAX;
        }

        /* Pack bytes little-endian into 32-bit TXD FIFO words (pad unused trailing bytes 0xFF) */
        size_t words = (chunk + 3U) / 4U;
        for (size_t w = 0; w < words; ++w) {
            uint32_t word = 0xFFFFFFFFU;
            size_t base = offset + w * 4U;
            for (size_t b = 0; b < 4U && (w * 4U + b) < chunk; ++b) {
                word &= ~(0xFFU << (b * 8U));
                word |= ((uint32_t)buf[base + b]) << (b * 8U);
            }
            /* Poll true TXFULL bit (bit 3) rather than threshold-based TXNOTFULL */
            if (wait_isr_clear(GQSPI_ISR_TXFULL_MASK) != 0) {
                return K26_ERR_GQSPI_TIMEOUT;
            }
            gqspi_write(GQSPI_TXD_OFFSET, word);
        }

        if (wait_isr_clear(GQSPI_ISR_GENFIFOFULL_MASK) != 0) {
            return K26_ERR_GQSPI_TIMEOUT;
        }

        /* Queue GenFIFO TX entry for exact byte count */
        uint32_t entry = GQSPI_GENFIFO_MODE_SPI |
                         GQSPI_GENFIFO_CS_LOWER |
                         GQSPI_GENFIFO_BUS_LOWER |
                         GQSPI_GENFIFO_DATA_XFER |
                         GQSPI_GENFIFO_TX |
                         (uint32_t)chunk;
        gqspi_write(GQSPI_GEN_FIFO_OFFSET, entry);
        start_gen_fifo();

        if (wait_isr_set(GQSPI_ISR_GENFIFOEMPTY_MASK | GQSPI_ISR_TXEMPTY_MASK) != 0) {
            return K26_ERR_GQSPI_TIMEOUT;
        }
        offset += chunk;
    }
    return 0;
}

int gqspi_rx(uint8_t *buf, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = len - offset;
        if (chunk > GQSPI_PIO_CHUNK_MAX) {
            chunk = GQSPI_PIO_CHUNK_MAX;
        }

        /* Flush stale RX FIFO words if any */
        uint32_t flush_guard = 128U;
        while ((gqspi_read(GQSPI_ISR_OFFSET) & GQSPI_ISR_RXNEMPTY_MASK) && flush_guard-- > 0U) {
            (void)gqspi_read(GQSPI_RXD_OFFSET);
        }

        if (wait_isr_clear(GQSPI_ISR_GENFIFOFULL_MASK) != 0) {
            return K26_ERR_GQSPI_TIMEOUT;
        }

        /* Queue GenFIFO RX entry for exact byte count */
        uint32_t entry = GQSPI_GENFIFO_MODE_SPI |
                         GQSPI_GENFIFO_CS_LOWER |
                         GQSPI_GENFIFO_BUS_LOWER |
                         GQSPI_GENFIFO_DATA_XFER |
                         GQSPI_GENFIFO_RX |
                         (uint32_t)chunk;
        gqspi_write(GQSPI_GEN_FIFO_OFFSET, entry);
        start_gen_fifo();

        size_t words = (chunk + 3U) / 4U;
        for (size_t w = 0; w < words; ++w) {
            if (wait_isr_set(GQSPI_ISR_RXNEMPTY_MASK) != 0) {
                return K26_ERR_GQSPI_TIMEOUT;
            }
            uint32_t word = gqspi_read(GQSPI_RXD_OFFSET);
            size_t base = offset + w * 4U;
            for (size_t b = 0; b < 4U && (w * 4U + b) < chunk; ++b) {
                buf[base + b] = (uint8_t)((word >> (b * 8U)) & 0xFFU);
            }
        }

        if (wait_isr_set(GQSPI_ISR_GENFIFOEMPTY_MASK) != 0) {
            return K26_ERR_GQSPI_TIMEOUT;
        }
        offset += chunk;
    }
    return 0;
}

int gqspi_xfer(const uint8_t *tx_buf, size_t tx_len,
               uint8_t *rx_buf, size_t rx_len)
{
    int rc = gqspi_cs_assert();
    if (rc != 0) {
        return rc;
    }
    if (tx_buf && tx_len > 0U) {
        rc = gqspi_tx(tx_buf, tx_len);
    }
    if (rc == 0 && rx_buf && rx_len > 0U) {
        rc = gqspi_rx(rx_buf, rx_len);
    }
    int deassert_rc = gqspi_cs_deassert();
    return (rc != 0) ? rc : deassert_rc;
}
