/*
 * main.c - preOBD STM32F405 bootloader (OTA_PLAN.md §5.1).
 *
 *  1. A reboot-to-DFU request goes straight to the ROM bootloader.
 *  2. The IWDG starts at its longest timeout.
 *  3. BOR is raised once, so no flash write runs on a sagging supply.
 *  4. The journal on the NOR decides: install, test boot, roll back, or just
 *     check the app slot and jump (lib/ota_common, ota_boot_run).
 *  5. With nothing bootable, the LED blinks for a few seconds and the chip
 *     restarts into its ROM USB DFU bootloader, so the next upload reaches it
 *     without the BOOT0 jumper. It stays there until an upload or a power
 *     cycle (which comes back here, and so to DFU again). A restore step
 *     that failed blinks the same way, then resets and retries instead; after
 *     three in a row the rollback is given up (ota_boot_run), so a USB upload
 *     can recover the board.
 */
#include <stdint.h>

#include "hw.h"
#include "ota_boot.h"
#include "ota_image.h"
#include "ota_layout.h"
#include "ota_nor.h"
#include "ota_spi3.h"

#ifndef BL_BOARD_ID
#error "BL_BOARD_ID: set the board id (OTA_BOARD_*) in platformio.ini"
#endif

#define BL_VERSION 2u    /* bump on any change the app may need to know about */

/* Read by the app at 0x08007FC0 (the last 64 bytes of sector 1). */
typedef struct {
    uint32_t magic;      /* 'PBLV' */
    uint32_t version;
    uint32_t board_id;
    uint32_t reserved[13];
} bl_info_t;

__attribute__((section(".bl_info"), used))
const bl_info_t bl_info = { 0x564C4250u, BL_VERSION, BL_BOARD_ID, { 0 } };

/* ---- flash interface over the real parts ---- */

static bool s_nor_ok;
static const ota_nor_bus_t *s_nor;

static bool nor_erase(void *ctx, uint32_t addr, uint32_t size) {
    (void)ctx;
    return s_nor_ok && ota_nor_erase(s_nor, addr, size);
}

static bool nor_program(void *ctx, uint32_t addr, const uint8_t *src, uint32_t len) {
    (void)ctx;
    return s_nor_ok && ota_nor_program(s_nor, addr, src, len);
}

static void nor_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t len) {
    (void)ctx;
    ota_nor_read(s_nor, addr, dst, len);
}

static void kick(void *ctx) { (void)ctx; hw_watchdog_kick(); }

static const ota_flash_t kFlash = {
    0, hw_int_erase, hw_int_program, hw_int_read, nor_erase, nor_program, nor_read, kick,
    0, 0,   /* no background erase: the bootloader waits for each one */
};

/* ---- nothing to boot ---- */

/* Three short blinks, then a pause, `rounds` times (about 1.6 s each). */
static void blink(int rounds) {
    hw_led_init();
    for (int round = 0; round < rounds; ++round) {
        for (int i = 0; i < 3; ++i) {
            hw_led(true);  hw_delay_ms(120);
            hw_led(false); hw_delay_ms(120);
        }
        hw_delay_ms(900);
    }
}

/* Nothing to start: to ROM DFU, so the next upload needs no jumper. */
__attribute__((noreturn)) static void stay(void) {
    blink(3);
    hw_reboot_to_rom_dfu();
}

/* Consecutive OTA_BOOT_RETRYs, kept in RAM across our own resets (startup
 * doesn't zero .noinit). After a power-on it holds garbage: the magic and the
 * inverted copy reject that as 0. */
#define RETRY_MAGIC 0x52545259u   /* "RTRY" */
static struct { uint32_t magic, count, inv; } s_retry __attribute__((section(".noinit")));

static uint8_t retries_get(void) {
    if (s_retry.magic != RETRY_MAGIC || s_retry.inv != ~s_retry.count || s_retry.count > 255)
        return 0;
    return (uint8_t)s_retry.count;
}

static void retries_set(uint32_t n) {
    s_retry.magic = RETRY_MAGIC;
    s_retry.count = n;
    s_retry.inv = ~n;
}

/* A restore step failed: blink, reset, and run the journal again (after
 * OTA_MAX_RETRIES, ota_boot_run gives the rollback up). */
__attribute__((noreturn)) static void retry(uint8_t done) {
    retries_set((uint32_t)done + 1u);
    blink(3);
    hw_reset();
}

int main(void) {
    hw_rom_dfu_check();
    hw_watchdog_start();
    hw_bor_ensure();

    s_nor = ota_spi3_begin(kick);
    uint32_t id = ota_nor_init(s_nor);
    s_nor_ok = ota_nor_capacity(id) >= 0x200000u;

    const uint8_t retries = retries_get();
    ota_boot_action_t act;
    if (s_nor_ok) {
        act = ota_boot_run(&kFlash, BL_BOARD_ID, retries);
    } else {
        /* No NOR (unfitted, dead): no journal, no backup. Boot a sound app. */
        ota_image_info_t info;
        act = ota_image_parse(&kFlash, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &info) == OTA_IMG_OK
                  ? OTA_BOOT_JUMP : OTA_BOOT_STAY;
    }
    if (act == OTA_BOOT_RETRY) retry(retries);
    retries_set(0);
    if (act == OTA_BOOT_JUMP) hw_jump_to_app(OTA_APP_VECTOR_ADDR);
    stay();
}
