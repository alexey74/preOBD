/*
 * ota_spi3.h - the OTA NOR's SPI bus on the STM32F405: SPI3 on PB3 (SCK),
 * PB4 (MISO), PB5 (MOSI), CS on PA15, on the Feather and on the v1 board
 * (OTA_PLAN.md §3.2). Register level, polled, no interrupts or DMA, so the
 * bootloader (reset clocks) and the app (Arduino core) share it.
 *
 * In the app these pins are the board's on-board flash, reserved for it by
 * board.h (BOARD_RESERVED_PINS): nothing else may claim them.
 */
#ifndef OTA_SPI3_H
#define OTA_SPI3_H

#include "ota_nor.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Clock the GPIOs and SPI3, set the pins, and return the bus. SPI3 runs at
 * PCLK1/2: 8 MHz from the bootloader's 16 MHz HSI, 21 MHz in the app.
 * `kick` feeds the watchdog during long erases (may be NULL). */
const ota_nor_bus_t *ota_spi3_begin(void (*kick)(void *ctx));

/* SPI3 and its pins back to reset state (the GPIO ports are left clocked). */
void ota_spi3_end(void);

#ifdef __cplusplus
}
#endif

#endif /* OTA_SPI3_H */
