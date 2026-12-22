#ifndef K26_CRC32_H
#define K26_CRC32_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t k26_crc32_init(void);
uint32_t k26_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t k26_crc32_final(uint32_t crc);
uint32_t k26_crc32_compute(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* K26_CRC32_H */
