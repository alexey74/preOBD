/*
 * ota_copy.c - see ota_copy.h.
 */
#include "ota_copy.h"

#include <string.h>

#include "ota_layout.h"

#define CHUNK 256u

int ota_app_sector_count(uint32_t size) {
    int n = 0;
    for (int s = OTA_APP_FIRST_SECTOR; s < OTA_INT_SECTOR_COUNT; ++s) {
        if (ota_int_sector_addr(s) - OTA_APP_SLOT_ADDR >= size) break;
        ++n;
    }
    return n;
}

bool ota_copy_nor_to_int(const ota_flash_t *f, int sector, uint32_t src, uint32_t len) {
    uint32_t dst = ota_int_sector_addr(sector);
    uint8_t buf[CHUNK], back[CHUNK];
    if (len > ota_int_sector_size(sector)) return false;
    ota_kick(f);
    if (!f->int_erase(f->ctx, sector)) return false;
    ota_kick(f);
    for (uint32_t o = 0; o < len; o += CHUNK) {
        uint32_t n = len - o < CHUNK ? len - o : CHUNK;
        f->nor_read(f->ctx, src + o, buf, n);
        if (!f->int_program(f->ctx, dst + o, buf, n)) return false;
        f->int_read(f->ctx, dst + o, back, n);
        if (memcmp(buf, back, n) != 0) return false;
        if ((o & 0x3FFFu) == 0) ota_kick(f);
    }
    return true;
}

bool ota_copy_int_to_nor_noerase(const ota_flash_t *f, uint32_t src, uint32_t dst, uint32_t len) {
    uint8_t buf[CHUNK], back[CHUNK];
    for (uint32_t o = 0; o < len; o += CHUNK) {
        uint32_t n = len - o < CHUNK ? len - o : CHUNK;
        f->int_read(f->ctx, src + o, buf, n);
        if (!f->nor_program(f->ctx, dst + o, buf, n)) return false;
        f->nor_read(f->ctx, dst + o, back, n);
        if (memcmp(buf, back, n) != 0) return false;
    }
    return true;
}

bool ota_copy_int_to_nor(const ota_flash_t *f, uint32_t src, uint32_t dst, uint32_t len) {
    uint8_t buf[CHUNK], back[CHUNK];
    for (uint32_t o = 0; o < len; o += CHUNK) {
        if ((o % OTA_NOR_SECTOR) == 0) {
            ota_kick(f);
            if (!f->nor_erase(f->ctx, dst + o, OTA_NOR_SECTOR)) return false;
        }
        uint32_t n = len - o < CHUNK ? len - o : CHUNK;
        f->int_read(f->ctx, src + o, buf, n);
        if (!f->nor_program(f->ctx, dst + o, buf, n)) return false;
        f->nor_read(f->ctx, dst + o, back, n);
        if (memcmp(buf, back, n) != 0) return false;
    }
    return true;
}
