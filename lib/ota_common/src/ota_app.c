/*
 * ota_app.c - see ota_app.h.
 */
#include "ota_app.h"

#include <string.h>

#include "ota_copy.h"
#include "ota_image.h"
#include "ota_layout.h"

bool ota_app_confirm(const ota_flash_t *f, ota_journal_t *j) {
    if (j->cur.state != OTA_ST_TESTING) return true;
    ota_rec_t r = ota_journal_next(j, OTA_ST_CONFIRMED);
    return ota_journal_append(f, j, &r);
}

bool ota_app_ack(const ota_flash_t *f, ota_journal_t *j) {
    bool refused = j->cur.state == OTA_ST_IDLE && j->cur.arg != OTA_R_NONE;
    if (j->cur.state != OTA_ST_ROLLED_BACK && !refused) return true;
    ota_rec_t r = ota_journal_next(j, OTA_ST_IDLE);
    return ota_journal_append(f, j, &r);
}

ota_reason_t ota_app_mark_staged(const ota_flash_t *f, ota_journal_t *j, uint8_t board_id) {
    ota_image_info_t st;
    if (ota_image_check(f, OTA_MEM_NOR, OTA_NOR_STAGING, &st) != OTA_IMG_OK) return OTA_R_STAGING_INVALID;
    return ota_app_mark_staged_info(f, j, &st, board_id);
}

ota_reason_t ota_app_mark_staged_info(const ota_flash_t *f, ota_journal_t *j,
                                      const ota_image_info_t *st, uint8_t board_id) {
    if (!st->has_board_id || st->board_id != board_id) return OTA_R_WRONG_BOARD;
    ota_rec_t r = ota_journal_next(j, OTA_ST_STAGED);
    memcpy(r.hash_a, st->sha256, 8);
    memset(r.hash_b, 0, 8);
    return ota_journal_append(f, j, &r) ? OTA_R_NONE : OTA_R_STAGING_INVALID;
}

bool ota_app_recheck_backup(const ota_flash_t *f, ota_journal_t *j) {
    ota_image_info_t app;
    if (j->cur.state != OTA_ST_BACKUP_READY) return false;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) == OTA_IMG_OK &&
        memcmp(app.sha256, j->cur.hash_b, 8) == 0) {
        return false;
    }
    ota_rec_t r = ota_journal_next(j, OTA_ST_STAGED);
    memset(r.hash_b, 0, 8);
    return ota_journal_append(f, j, &r);
}

enum { BK_ERASE = 0, BK_ERASING, BK_PROGRAM, BK_VERIFY };

#define BK_CHUNK 1024u

bool ota_backup_begin(const ota_flash_t *f, const ota_journal_t *j, ota_backup_job_t *job) {
    job->active = false;
    if (j->cur.state != OTA_ST_STAGED) return false;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &job->app) != OTA_IMG_OK) return false;
    job->off = 0;
    job->total = job->app.total_size;
    job->phase = BK_ERASE;
    job->active = true;
    return true;
}

static int backup_fail(ota_backup_job_t *job) {
    job->active = false;
    return -1;
}

int ota_backup_step(const ota_flash_t *f, ota_journal_t *j, ota_backup_job_t *job) {
    if (!job->active) return -1;
    switch (job->phase) {
    case BK_ERASE:
        if (!ota_nor_erase_begin(f, OTA_NOR_BACKUP + job->off, OTA_NOR_SECTOR)) return backup_fail(job);
        job->phase = BK_ERASING;
        return 0;
    case BK_ERASING:
        if (ota_nor_erasing(f)) return 0;
        job->phase = BK_PROGRAM;
        return 0;
    case BK_PROGRAM: {
        uint32_t n = job->total - job->off;
        if (n > BK_CHUNK) n = BK_CHUNK;
        if (!ota_copy_int_to_nor_noerase(f, OTA_APP_SLOT_ADDR + job->off, OTA_NOR_BACKUP + job->off, n))
            return backup_fail(job);
        job->off += n;
        if (job->off >= job->total) {
            ota_verify_begin(&job->vj, OTA_MEM_NOR, OTA_NOR_BACKUP, &job->app, 0);
            job->phase = BK_VERIFY;
        } else if ((job->off % OTA_NOR_SECTOR) == 0) {
            job->phase = BK_ERASE;
        }
        return 0;
    }
    case BK_VERIFY: {
        ota_img_result_t res;
        if (!ota_verify_step(f, &job->vj, &job->app, &res, NULL)) return 0;
        job->active = false;
        /* The backup must be the image that is running now, untouched. */
        ota_image_info_t bk;
        if (res != OTA_IMG_OK || j->cur.state != OTA_ST_STAGED ||
            ota_image_parse(f, OTA_MEM_NOR, OTA_NOR_BACKUP, &bk) != OTA_IMG_OK ||
            memcmp(bk.sha256, job->app.sha256, 32) != 0) {
            return -1;
        }
        ota_rec_t r = ota_journal_next(j, OTA_ST_BACKUP_READY);
        memcpy(r.hash_b, bk.sha256, 8);
        return ota_journal_append(f, j, &r) ? 1 : -1;
    }
    }
    return backup_fail(job);
}

bool ota_app_request_install(const ota_flash_t *f, ota_journal_t *j, uint32_t arg) {
    if (j->cur.state != OTA_ST_BACKUP_READY) return false;
    ota_image_info_t app;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK ||
        memcmp(app.sha256, j->cur.hash_b, 8) != 0) {
        return false;   /* the running image isn't the one backed up */
    }
    if (!ota_copy_int_to_nor(f, OTA_CFG_ADDR, OTA_NOR_CFG_BACKUP, OTA_CFG_SIZE)) return false;
    ota_rec_t r = ota_journal_next(j, OTA_ST_INSTALL_REQUESTED);
    r.arg = arg;
    return ota_journal_append(f, j, &r);
}
