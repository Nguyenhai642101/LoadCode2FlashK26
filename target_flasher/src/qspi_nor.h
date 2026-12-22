#ifndef K26_QSPI_NOR_H
#define K26_QSPI_NOR_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t jedec_id;    /* (mfg << 16) | (type << 8) | cap */
    uint32_t size_bytes;  /* Detected capacity in bytes */
    uint8_t  is_micron;   /* 1 if Micron (uses Flag Status Register 0x70) */
} QspiFlashInfo;

int qspi_nor_probe(QspiFlashInfo *info);
int qspi_nor_unlock_bp(const QspiFlashInfo *info);
int qspi_nor_erase_64k(const QspiFlashInfo *info, uint32_t addr);
int qspi_nor_program_page(const QspiFlashInfo *info, uint32_t addr,
                          const uint8_t *data, size_t len);
int qspi_nor_read(uint32_t addr, uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* K26_QSPI_NOR_H */
