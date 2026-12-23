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
    if (!st.has_board_id || st.board_id != board_id) return OTA_R_WRONG_BOARD;
    ota_rec_t r = ota_journal_next(j, OTA_ST_STAGED);
    memcpy(r.hash_a, st.sha256, 8);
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

bool ota_backup_begin(const ota_flash_t *f, const ota_journal_t *j, ota_backup_job_t *job) {
    ota_image_info_t app;
    job->active = false;
    if (j->cur.state != OTA_ST_STAGED) return false;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK) return false;
    job->off = 0;
    job->total = app.total_size;
    job->active = true;
    return true;
}

int ota_backup_step(const ota_flash_t *f, ota_journal_t *j, ota_backup_job_t *job) {
    if (!job->active) return -1;
    if (job->off < job->total) {
        uint32_t n = job->total - job->off;
        if (n > OTA_NOR_SECTOR) n = OTA_NOR_SECTOR;
        if (!ota_copy_int_to_nor(f, OTA_APP_SLOT_ADDR + job->off, OTA_NOR_BACKUP + job->off, n)) {
            job->active = false;
            return -1;
        }
        job->off += n;
        return 0;
    }
    job->active = false;
    ota_image_info_t app, bk;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK ||
        ota_image_check(f, OTA_MEM_NOR, OTA_NOR_BACKUP, &bk) != OTA_IMG_OK ||
        memcmp(app.sha256, bk.sha256, 32) != 0 || j->cur.state != OTA_ST_STAGED) {
        return -1;
    }
    ota_rec_t r = ota_journal_next(j, OTA_ST_BACKUP_READY);
    memcpy(r.hash_b, bk.sha256, 8);
    return ota_journal_append(f, j, &r) ? 1 : -1;
}

bool ota_app_request_install(const ota_flash_t *f, ota_journal_t *j) {
    if (j->cur.state != OTA_ST_BACKUP_READY) return false;
    ota_image_info_t app;
    if (ota_image_parse(f, OTA_MEM_INT, OTA_APP_SLOT_ADDR, &app) != OTA_IMG_OK ||
        memcmp(app.sha256, j->cur.hash_b, 8) != 0) {
        return false;   /* the running image isn't the one backed up */
    }
    if (!ota_copy_int_to_nor(f, OTA_CFG_ADDR, OTA_NOR_CFG_BACKUP, OTA_CFG_SIZE)) return false;
    ota_rec_t r = ota_journal_next(j, OTA_ST_INSTALL_REQUESTED);
    return ota_journal_append(f, j, &r);
}
