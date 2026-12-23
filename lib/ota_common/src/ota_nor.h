/*
 * ota_nor.h - SPI NOR commands (W25Q / GD25Q class, 3-byte addresses).
 *
 * Shared by the bootloader (bare-metal SPI3) and the app (Arduino SPI): each
 * supplies the bus, ota_nor does the command sequences, page splitting and
 * busy polling. Standard single-SPI commands only, so any 25-series part of
 * 2-16 MB works (OTA_PLAN.md §3.2).
 */
#ifndef OTA_NOR_H
#define OTA_NOR_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ota_nor_bus {
    void *ctx;
    /* Drive CS: true = selected (low). */
    void (*select)(void *ctx, bool on);
    /* Full-duplex transfer. tx NULL sends 0xFF; rx NULL discards. */
    void (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);
    /* Feed the watchdog while polling a long erase. May be NULL. */
    void (*kick)(void *ctx);
} ota_nor_bus_t;

#define OTA_NOR_PAGE        256u
#define OTA_NOR_BLOCK       0x10000u     /* 64 KB block erase */

/* Wake from deep power-down (0xAB) and return the JEDEC id (0x9F) as
 * 0xMMTTCC (manufacturer, type, capacity); 0 or 0xFFFFFF = no chip. */
uint32_t ota_nor_init(const ota_nor_bus_t *b);
/* Capacity in bytes from a JEDEC id (2^cc), 0 if implausible. */
uint32_t ota_nor_capacity(uint32_t jedec);

void ota_nor_read(const ota_nor_bus_t *b, uint32_t addr, uint8_t *dst, uint32_t len);
/* Page program, split at 256-byte boundaries; waits for each page. */
bool ota_nor_program(const ota_nor_bus_t *b, uint32_t addr, const uint8_t *src, uint32_t len);
/* Erase [addr, addr+size), both 4 KB aligned, using 64 KB block erases where
 * aligned. Blocks until done. */
bool ota_nor_erase(const ota_nor_bus_t *b, uint32_t addr, uint32_t size);

/* Non-blocking erase for the app's loop: start one 4 KB (size 0x1000) or
 * 64 KB (size 0x10000, aligned) erase, then poll ota_nor_busy(). */
bool ota_nor_erase_start(const ota_nor_bus_t *b, uint32_t addr, uint32_t size);
bool ota_nor_busy(const ota_nor_bus_t *b);

#ifdef __cplusplus
}
#endif

#endif /* OTA_NOR_H */
