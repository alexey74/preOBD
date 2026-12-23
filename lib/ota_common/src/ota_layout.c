/*
 * ota_layout.c - F405 internal flash sector geometry.
 */
#include "ota_layout.h"

uint32_t ota_int_sector_addr(int s) {
    if (s < 4) return OTA_INT_FLASH_BASE + 0x4000u * (uint32_t)s;
    if (s == 4) return OTA_INT_FLASH_BASE + 0x10000u;
    return OTA_INT_FLASH_BASE + 0x20000u * (uint32_t)(s - 4);
}

uint32_t ota_int_sector_size(int s) {
    if (s < 4) return 0x4000u;
    if (s == 4) return 0x10000u;
    return 0x20000u;
}
