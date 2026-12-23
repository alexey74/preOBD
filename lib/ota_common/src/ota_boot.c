/*
 * ota_boot.c - the bootloader's state machine (OTA_PLAN.md §5.3).
 *
 * Rules that make it power-cut safe:
 *  - a step's record is written only after the step is verified, so a cut
 *    repeats the step, never skips it;
 *  - the app slot is overwritten only while a verified backup of the running
 *    image (and of the config) sits in NOR;
 *  - the image in the app slot is never trusted after an install or rollback
 *    until its SHA-256 has been checked.
 * A steady-state boot only parses the app's header and trailer (no hashing),
 * to keep the normal boot fast.
 */
#include "ota_boot.h"

#include <string.h>

#include "ota_copy.h"
#include "ota_image.h"
#include "ota_journal.h"
#include "ota_layout.h"

/* Append; if the journal can't be written, carry on with the state in RAM so
 * this boot still completes (it just won't be resumable from here). */
static void record(const ota_flash_t *f, ota_journal_t *j, const ota_rec_t *r) {
    if (!ota_journal_append(f, j, r)) {
        j->cur = *r;
        j->cur.seq = j->cur.seq + 1;
    }
}

static void start_rollback(const ota_flash_t *f, ota_journal_t *j, ota_reason_t cause,
                           bool restore_cfg) {
    ota_rec_t r = ota_journal_next(j, OTA_ST_ROLLBACK);
    r.n = restore_cfg ? 1 : 0;
    r.arg = cause;
    record(f, j, &r);
}

/* Copy app-slot sector index k (sector OTA_APP_FIRST_SECTOR + k) of an image
 * of `total` bytes from NOR slot `nor_slot`. */
static bool copy_app_sector(const ota_flash_t *f, int k, uint32_t nor_slot, uint32_t total) {
    int s = OTA_APP_FIRST_SECTOR + k;
    uint32_t off = ota_int_sector_addr(s) - OTA_APP_SLOT_ADDR;
    uint32_t len = total - off;
    if (len > ota_int_sector_size(s)) len = ota_int_sector_size(s);
    return ota_copy_nor_to_int(f, s, nor_slot + off, len);
}

/* A rollback that can't finish: record it, then run what's in the slot if
 * it is intact, else nothing (the bootloader goes to USB DFU). */
static ota_boot_action_t give_up_rollback(const ota_flash_t *f, ota_journal_t *j) {
    ota_image_info_t app;
    ota_rec_t r = ota_journal_next(j, OTA_ST_IDLE);
    r.arg = OTA_R_ROLLBACK_FAILED;
    record(f, j, &r);
    return ota_image_check(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) == OTA_IMG_OK
               ? OTA_BOOT_JUMP : OTA_BOOT_STAY;
}

ota_boot_action_t ota_boot_run(const ota_flash_t *f, uint8_t board_id, uint8_t retries) {
    ota_journal_t j;
    ota_image_info_t app, st, bk;
    ota_journal_load(f, &j);

    for (int guard = 0; guard < 16; ++guard) {
        const ota_rec_t cur = j.cur;
        ota_rec_t r;

        switch (cur.state) {
        case OTA_ST_INSTALL_REQUESTED: {
            ota_reason_t why = OTA_R_NONE;
            if (ota_image_check(f, OTA_MEM_NOR, OTA_NOR_STAGING, &st) != OTA_IMG_OK ||
                memcmp(st.sha256, cur.hash_a, 8) != 0) {
                why = OTA_R_STAGING_INVALID;
            } else if (!st.has_board_id || st.board_id != board_id) {
                why = OTA_R_WRONG_BOARD;
            } else if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK ||
                       ota_image_check(f, OTA_MEM_NOR, OTA_NOR_BACKUP, &bk) != OTA_IMG_OK ||
                       memcmp(bk.sha256, app.sha256, 32) != 0) {
                why = OTA_R_BACKUP_INVALID;
            }
            if (why != OTA_R_NONE) {
                r = ota_journal_next(&j, OTA_ST_IDLE);
                r.arg = why;
            } else {
                r = ota_journal_next(&j, OTA_ST_INSTALLING);
                r.arg = cur.arg;   /* OTA_ARG_NEEDS_LINK on to TESTING */
                memcpy(r.hash_a, st.sha256, 8);
                memcpy(r.hash_b, bk.sha256, 8);
            }
            record(f, &j, &r);
            continue;
        }

        case OTA_ST_INSTALLING: {
            if (ota_image_parse(f, OTA_MEM_NOR, OTA_NOR_STAGING, &st) != OTA_IMG_OK ||
                memcmp(st.sha256, cur.hash_a, 8) != 0) {
                start_rollback(f, &j, OTA_R_INSTALL_FAILED, true);
                continue;
            }
            int n = ota_app_sector_count(st.total_size);
            bool ok = true;
            for (int k = cur.k; k < n; ++k) {
                if (!copy_app_sector(f, k, OTA_NOR_STAGING, st.total_size)) {
                    ok = false;
                    break;
                }
                r = j.cur;
                r.k = (uint16_t)(k + 1);
                record(f, &j, &r);
            }
            if (ok && ota_image_check(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) == OTA_IMG_OK &&
                memcmp(app.sha256, cur.hash_a, 8) == 0) {
                r = ota_journal_next(&j, OTA_ST_TESTING);
                r.arg = cur.arg;
                record(f, &j, &r);
            } else {
                start_rollback(f, &j, OTA_R_INSTALL_FAILED, true);
            }
            continue;
        }

        case OTA_ST_TESTING: {
            if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK) {
                start_rollback(f, &j, OTA_R_APP_INVALID, true);
                continue;
            }
            if (memcmp(app.sha256, cur.hash_a, 8) != 0) {
                /* Something else was flashed (USB) during the test: a USB
                 * upload always wins. */
                r = ota_journal_next(&j, OTA_ST_CONFIRMED);
                memcpy(r.hash_a, app.sha256, 8);
                record(f, &j, &r);
                return OTA_BOOT_JUMP;
            }
            if (cur.n >= OTA_MAX_TEST_BOOTS) {
                start_rollback(f, &j, OTA_R_NOT_CONFIRMED, true);
                continue;
            }
            r = cur;
            r.n = (uint8_t)(cur.n + 1);
            record(f, &j, &r);
            return OTA_BOOT_JUMP;
        }

        case OTA_ST_ROLLBACK: {
            if (retries >= OTA_MAX_RETRIES) return give_up_rollback(f, &j);
            if (ota_image_check(f, OTA_MEM_NOR, OTA_NOR_BACKUP, &bk) != OTA_IMG_OK) {
                /* Nothing to restore from. Run what's in the slot if intact. */
                if (ota_image_check(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) == OTA_IMG_OK) {
                    r = ota_journal_next(&j, OTA_ST_IDLE);
                    r.arg = OTA_R_ROLLBACK_FAILED;
                    record(f, &j, &r);
                    return OTA_BOOT_JUMP;
                }
                return OTA_BOOT_STAY;
            }
            int n = ota_app_sector_count(bk.total_size);
            int steps = n + (cur.n ? 2 : 0);   /* + config sectors 2 and 3 */
            for (int k = cur.k; k < steps; ++k) {
                bool ok;
                if (k < n) {
                    ok = copy_app_sector(f, k, OTA_NOR_BACKUP, bk.total_size);
                } else {
                    int c = k - n;
                    ok = ota_copy_nor_to_int(f, OTA_CFG_FIRST_SECTOR + c,
                                             OTA_NOR_CFG_BACKUP + (uint32_t)c * 0x4000u, 0x4000u);
                }
                if (!ok) return OTA_BOOT_RETRY;  /* the bootloader resets and retries */
                r = j.cur;
                r.k = (uint16_t)(k + 1);
                record(f, &j, &r);
            }
            if (ota_image_check(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK ||
                memcmp(app.sha256, bk.sha256, 32) != 0) {
                return OTA_BOOT_RETRY;
            }
            r = ota_journal_next(&j, OTA_ST_ROLLED_BACK);
            memcpy(r.hash_a, bk.sha256, 8);
            r.arg = cur.arg;
            record(f, &j, &r);
            return OTA_BOOT_JUMP;
        }

        default:   /* IDLE, CONFIRMED, RECEIVING, STAGED, BACKUP_READY, ROLLED_BACK */
            if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) == OTA_IMG_OK) {
                return OTA_BOOT_JUMP;
            }
            if (ota_image_check(f, OTA_MEM_NOR, OTA_NOR_BACKUP, &bk) == OTA_IMG_OK) {
                start_rollback(f, &j, OTA_R_APP_INVALID, false);
                continue;
            }
            return OTA_BOOT_STAY;
        }
    }
    return OTA_BOOT_STAY;
}
