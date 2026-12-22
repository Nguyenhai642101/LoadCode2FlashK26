#ifndef K26_GQSPI_H
#define K26_GQSPI_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 0 on success, non-zero (K26_ERR_GQSPI_TIMEOUT) on timeout */
int  gqspi_init(void);
int  gqspi_cs_assert(void);
int  gqspi_cs_deassert(void);
int  gqspi_tx(const uint8_t *buf, size_t len);
int  gqspi_rx(uint8_t *buf, size_t len);

/* Convenience full transaction: CS assert -> TX -> optional RX -> CS deassert */
int  gqspi_xfer(const uint8_t *tx_buf, size_t tx_len,
                uint8_t *rx_buf, size_t rx_len);

#ifdef K26_HOST_TEST
/* Host unit-test MMIO hooks so gqspi.c & qspi_nor.c can be tested directly on PC */
typedef void (*gqspi_mmio_write_fn)(uint32_t addr, uint32_t val);
typedef uint32_t (*gqspi_mmio_read_fn)(uint32_t addr);
void gqspi_set_host_mmio(gqspi_mmio_write_fn wfn, gqspi_mmio_read_fn rfn);
#endif

#ifdef __cplusplus
}
#endif

#endif /* K26_GQSPI_H */
