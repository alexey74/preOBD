/*
 * ota_app.h - the app's side of the journal (OTA_PLAN.md §6): confirming a new
 * image, staging, the background backup pre-copy, and requesting the install.
 */
#ifndef OTA_APP_H
#define OTA_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"
#include "ota_image.h"
#include "ota_journal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* TESTING → CONFIRMED. No-op (true) in any other state. */
bool ota_app_confirm(const ota_flash_t *f, ota_journal_t *j);

/* ROLLED_BACK, or IDLE with a refusal reason → plain IDLE, once reported. */
bool ota_app_ack(const ota_flash_t *f, ota_journal_t *j);

/*
 * The image in staging is complete: check it (hash, board) and record STAGED.
 * Returns OTA_R_NONE, OTA_R_STAGING_INVALID or OTA_R_WRONG_BOARD.
 */
ota_reason_t ota_app_mark_staged(const ota_flash_t *f, ota_journal_t *j, uint8_t board_id);

/* The same, for an image already verified (info from ota_image_parse, its
 * hash checked): no second pass over the image. */
ota_reason_t ota_app_mark_staged_info(const ota_flash_t *f, ota_journal_t *j,
                                      const ota_image_info_t *st, uint8_t board_id);

/*
 * At boot: BACKUP_READY whose backup isn't the running image (someone flashed
 * over USB since) goes back to STAGED, so the new running image is backed up
 * before an install. True if it did.
 */
bool ota_app_recheck_backup(const ota_flash_t *f, ota_journal_t *j);

/* Background copy of the running image to the NOR backup slot, in short
 * steps: start a 4 KB erase, see it finish, program 1 KB, or hash
 * OTA_STEP_BYTES of the copy at the end. */
typedef struct {
    bool             active;
    uint8_t          phase;     /* internal */
    uint32_t         off;       /* bytes copied            */
    uint32_t         total;
    ota_image_info_t app;       /* the running image       */
    ota_verify_job_t vj;
} ota_backup_job_t;

/* Start the copy; requires STAGED and an intact app slot. */
bool ota_backup_begin(const ota_flash_t *f, const ota_journal_t *j, ota_backup_job_t *job);

/*
 * One short step. Returns 0 while more remains, 1 when the backup is
 * complete, verified and BACKUP_READY recorded, -1 on failure (start again).
 */
int ota_backup_step(const ota_flash_t *f, ota_journal_t *j, ota_backup_job_t *job);

/*
 * SYSTEM UPDATE INSTALL: requires BACKUP_READY for the running image. Copies
 * the config sectors to NOR and records INSTALL_REQUESTED; the caller then
 * resets. False if the state or the backup isn't right. `arg` goes in the
 * record (OTA_ARG_NEEDS_LINK, or 0).
 */
bool ota_app_request_install(const ota_flash_t *f, ota_journal_t *j, uint32_t arg);

#ifdef __cplusplus
}
#endif

#endif /* OTA_APP_H */
