/*
 * ota_boot.h - what the bootloader does at each reset (OTA_PLAN.md §5.3).
 *
 * ota_boot_run() reads the journal, carries out any install or rollback step
 * by step (recording progress after each verified sector, so a power cut
 * repeats at most one sector), and says whether to jump to the app.
 */
#ifndef OTA_BOOT_H
#define OTA_BOOT_H

#include <stdint.h>

#include "ota_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Boots of a new image allowed before it must have confirmed itself. */
#define OTA_MAX_TEST_BOOTS 3

/* Consecutive OTA_BOOT_RETRYs before a rollback is given up (recorded as
 * IDLE / ROLLBACK_FAILED), so a sector that keeps failing can't loop forever
 * and a USB upload can recover the board. */
#define OTA_MAX_RETRIES 3

typedef enum {
    OTA_BOOT_JUMP = 0,   /* jump to the app at OTA_APP_VECTOR_ADDR            */
    OTA_BOOT_STAY,       /* no bootable app: wait for USB DFU or nRF recovery */
    OTA_BOOT_RETRY,      /* a restore step failed: reset and run the journal
                          * again (not DFU: it may succeed next time)         */
} ota_boot_action_t;

/* `board_id` is this bootloader's board (OTA_BOARD_*): a staged image for
 * another board is refused. `retries` is how many OTA_BOOT_RETRYs came
 * straight before this run (the caller keeps it across its resets; 0 after
 * a power-on). */
ota_boot_action_t ota_boot_run(const ota_flash_t *f, uint8_t board_id, uint8_t retries);

#ifdef __cplusplus
}
#endif

#endif /* OTA_BOOT_H */
