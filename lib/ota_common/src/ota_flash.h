/*
 * ota_flash.h - the flash interface ota_common runs against.
 *
 * The bootloader and the app each fill one in with their real drivers; the
 * native power-cut simulator fills one in with RAM arrays that can "lose
 * power" at any erase or program. Nothing in ota_common touches hardware
 * directly.
 *
 * Semantics both real parts share, and the simulator models:
 *  - erase sets a whole unit to 0xFF;
 *  - program can only clear bits, so programming over non-erased data
 *    leaves the AND of old and new (callers read back to verify).
 */
#ifndef OTA_FLASH_H
#define OTA_FLASH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ota_flash {
    void *ctx;
    /* Internal flash. Addresses are absolute (0x08xxxxxx). */
    bool (*int_erase)(void *ctx, int sector);
    bool (*int_program)(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len);
    void (*int_read)(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len);
    /* SPI NOR. Erase is in 4 KB sectors; addr and size are 4 KB aligned. */
    bool (*nor_erase)(void *ctx, uint32_t addr, uint32_t size);
    bool (*nor_program)(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len);
    void (*nor_read)(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len);
    /* Feed the watchdog during long work. May be NULL. */
    void (*kick)(void *ctx);
    /* Optional, for work that must not block (the app's loop): start a NOR
     * erase (4 KB, or 64 KB aligned) and return; poll nor_busy until false.
     * No program or read may be issued meanwhile. NULL: nor_erase is used,
     * and finishes before returning. */
    bool (*nor_erase_start)(void *ctx, uint32_t addr, uint32_t size);
    bool (*nor_busy)(void *ctx);
} ota_flash_t;

typedef enum { OTA_MEM_INT = 0, OTA_MEM_NOR = 1 } ota_mem_t;

static inline void ota_read(const ota_flash_t *f, ota_mem_t m, uint32_t addr,
                            void *dst, uint32_t len) {
    if (m == OTA_MEM_INT) f->int_read(f->ctx, addr, (uint8_t *)dst, len);
    else                  f->nor_read(f->ctx, addr, (uint8_t *)dst, len);
}

static inline void ota_kick(const ota_flash_t *f) {
    if (f->kick) f->kick(f->ctx);
}

/* Start an erase in the background if the driver can, else erase now. */
static inline bool ota_nor_erase_begin(const ota_flash_t *f, uint32_t addr, uint32_t size) {
    return f->nor_erase_start ? f->nor_erase_start(f->ctx, addr, size)
                              : f->nor_erase(f->ctx, addr, size);
}

/* True while a background erase is still running. */
static inline bool ota_nor_erasing(const ota_flash_t *f) {
    return f->nor_busy && f->nor_busy(f->ctx);
}

/* Bytes one background step reads and hashes: a few ms on the F405. */
#define OTA_STEP_BYTES 2048u

#ifdef __cplusplus
}
#endif

#endif /* OTA_FLASH_H */
