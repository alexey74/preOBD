/*
 * hw.h - the bootloader's few hardware drivers (bare metal, reset clocks).
 *
 * Everything runs on the 16 MHz HSI the chip resets to: no PLL, no
 * interrupts, flash caches left off (so a read after an erase or program
 * never sees stale data).
 */
#ifndef BL_HW_H
#define BL_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"

/* IWDG at its longest timeout (/256, reload 4095: about 22 s at the LSI's
 * fastest). The app retimes the running IWDG to its own policy. */
void hw_watchdog_start(void);
void hw_watchdog_kick(void);

/* RTC->BKP19R reboot-to-DFU request (the app's platformRebootToBootloader):
 * if set, clear it and start the ROM bootloader. Returns only if not set. */
void hw_rom_dfu_check(void);

/* Leave the request and reset: the next start enters the ROM bootloader
 * from reset state, with no watchdog running (a reset stops the IWDG). */
__attribute__((noreturn)) void hw_reboot_to_rom_dfu(void);

/* Reset the chip (starts this bootloader again). */
__attribute__((noreturn)) void hw_reset(void);

/* BOR level 3 (about 2.7 V) in the option bytes, written once if needed. */
void hw_bor_ensure(void);

/* Internal flash; refuses sectors 0-1 (this bootloader). */
bool hw_int_erase(void *ctx, int sector);
bool hw_int_program(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len);
void hw_int_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len);

/* Status LED, and a short busy-wait. */
void hw_led_init(void);
void hw_led(bool on);
void hw_delay_ms(uint32_t ms);

/* Put the GPIOs and SPI3 back to reset state, then start the app. */
__attribute__((noreturn)) void hw_jump_to_app(uint32_t vector_addr);

#endif /* BL_HW_H */
