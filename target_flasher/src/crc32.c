#include "crc32.h"

/* Standard IEEE 802.3 CRC-32 (polynomial 0xEDB88320 reflected) */
uint32_t k26_crc32_init(void)
{
    return 0xFFFFFFFFU;
}

uint32_t k26_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return crc;
}

uint32_t k26_crc32_final(uint32_t crc)
{
    return ~crc;
}

uint32_t k26_crc32_compute(const uint8_t *data, size_t len)
{
    return k26_crc32_final(k26_crc32_update(k26_crc32_init(), data, len));
}
