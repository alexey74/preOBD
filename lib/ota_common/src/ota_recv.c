/*
 * ota_recv.c - see ota_recv.h.
 */
#include "ota_recv.h"

#include <string.h>

#include "ota_app.h"
#include "ota_hash.h"
#include "ota_layout.h"

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* Layout written by scripts/ota_image.py manifest():
 *   0 "POTA", 4 version, 5 board id, 6-7 zero, 8 length u32, 12 SHA-256[32],
 *   44 major, 45 minor, 46 revision u16, 48 build u32, 52 min bootloader u16,
 *   54-63 zero. */
bool ota_manifest_parse(const uint8_t raw[OTA_MANIFEST_SIZE], ota_manifest_t *m) {
    if (memcmp(raw, "POTA", 4) != 0 || raw[4] != OTA_MANIFEST_VERSION) return false;
    m->board_id = raw[5];
    m->length = rd32(raw + 8);
    memcpy(m->sha256, raw + 12, 32);
    m->ver_major = raw[44];
    m->ver_minor = raw[45];
    m->ver_revision = rd16(raw + 46);
    m->ver_build = rd32(raw + 48);
    m->min_bootloader = rd16(raw + 52);
    return m->length >= OTA_HDR_SIZE;
}

static bool busy_state(uint8_t s) {
    return s == OTA_ST_INSTALL_REQUESTED || s == OTA_ST_INSTALLING ||
           s == OTA_ST_TESTING || s == OTA_ST_ROLLBACK;
}

/* Erase from `from` (4 KB aligned) to the end of the image, in the background. */
static void start_erasing(ota_recv_t *r, uint32_t from) {
    r->erase_at = from;
    r->erase_end = (r->man.length + OTA_NOR_SECTOR - 1u) & ~(OTA_NOR_SECTOR - 1u);
    r->phase = OTA_RXP_ERASING;
    r->active = true;
}

static void stop(ota_recv_t *r) {
    r->active = false;
    r->phase = OTA_RXP_IDLE;
}

bool ota_recv_resume(const ota_flash_t *f, const ota_journal_t *j, ota_recv_t *r) {
    uint8_t raw[OTA_MANIFEST_SIZE];
    stop(r);
    if (j->cur.state != OTA_ST_RECEIVING) return false;
    f->nor_read(f->ctx, OTA_NOR_MANIFEST, raw, sizeof raw);
    if (!ota_manifest_parse(raw, &r->man) || memcmp(r->man.sha256, j->cur.hash_a, 8) != 0 ||
        j->cur.arg > r->man.length || (j->cur.arg % OTA_RECV_COMMIT) != 0) {
        return false;
    }
    r->received = j->cur.arg;
    start_erasing(r, r->received);   /* past the commit may be part-written */
    return true;
}

ota_rx_result_t ota_recv_begin(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                               const uint8_t manifest[OTA_MANIFEST_SIZE],
                               uint8_t board_id, uint16_t bootloader_version) {
    ota_manifest_t m;
    if (!ota_manifest_parse(manifest, &m)) return OTA_RX_BAD_MANIFEST;
    if (m.board_id != board_id) return OTA_RX_WRONG_BOARD;
    if (m.length > OTA_SLOT_SIZE) return OTA_RX_TOO_BIG;
    if (m.min_bootloader > bootloader_version) return OTA_RX_OLD_BOOTLOADER;
    if (busy_state(j->cur.state)) return OTA_RX_BUSY;

    /* The same image already under way (the sender reconnected): carry on
     * where it is. */
    if (r->active && j->cur.state == OTA_ST_RECEIVING &&
        memcmp(r->man.sha256, m.sha256, 32) == 0 && r->man.length == m.length) {
        return OTA_RX_OK;
    }
    /* The same image, interrupted by a reset: carry on from the last commit. */
    if (ota_recv_resume(f, j, r) && memcmp(r->man.sha256, m.sha256, 32) == 0 &&
        r->man.length == m.length) {
        return OTA_RX_OK;
    }

    /* A new image: ota_recv_poll stores the manifest and records RECEIVING.
     * Until then the journal (and any staged image) is as it was. */
    stop(r);
    memcpy(r->raw, manifest, OTA_MANIFEST_SIZE);
    r->man = m;
    r->received = 0;
    r->erase_started = false;
    r->phase = OTA_RXP_MANIFEST;
    r->active = true;
    return OTA_RX_OK;
}

/* OTA_RXP_MANIFEST: erase its sector in the background, then program it and
 * record RECEIVING. False on a flash failure. */
static bool store_manifest(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r) {
    if (!r->erase_started) {
        r->erase_started = true;
        return ota_nor_erase_begin(f, OTA_NOR_MANIFEST, OTA_NOR_SECTOR);
    }
    if (ota_nor_erasing(f)) return true;
    uint8_t back[OTA_MANIFEST_SIZE];
    if (!f->nor_program(f->ctx, OTA_NOR_MANIFEST, r->raw, OTA_MANIFEST_SIZE)) return false;
    f->nor_read(f->ctx, OTA_NOR_MANIFEST, back, sizeof back);
    if (memcmp(back, r->raw, sizeof back) != 0) return false;
    ota_rec_t rec = ota_journal_next(j, OTA_ST_RECEIVING);
    memcpy(rec.hash_a, r->man.sha256, 8);
    memset(rec.hash_b, 0, 8);
    rec.arg = 0;
    if (!ota_journal_append(f, j, &rec)) return false;
    start_erasing(r, 0);
    return true;
}

static void record_idle(const ota_flash_t *f, ota_journal_t *j) {
    ota_rec_t rec = ota_journal_next(j, OTA_ST_IDLE);
    ota_journal_append(f, j, &rec);
}

ota_rx_result_t ota_recv_data(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint32_t offset, const uint8_t *data, uint32_t len,
                              uint8_t board_id) {
    (void)board_id;
    if (r->active && r->phase != OTA_RXP_DATA) return OTA_RX_WAIT;
    if (!r->active || r->phase != OTA_RXP_DATA || j->cur.state != OTA_ST_RECEIVING) return OTA_RX_NOT_STARTED;
    if (offset != r->received) return OTA_RX_BAD_OFFSET;
    if (len > r->man.length - r->received) return OTA_RX_TOO_BIG;

    while (len) {
        uint32_t at = r->received;
        /* At most one 256-byte page per program, as the part requires. */
        uint32_t n = 256u - (at % 256u);
        if (n > len) n = len;
        uint8_t back[256];
        if (!f->nor_program(f->ctx, OTA_NOR_STAGING + at, data, n)) return OTA_RX_FLASH;
        f->nor_read(f->ctx, OTA_NOR_STAGING + at, back, n);
        if (memcmp(back, data, n) != 0) return OTA_RX_FLASH;
        r->received += n;
        data += n;
        len -= n;
        if ((r->received % OTA_RECV_COMMIT) == 0 && r->received < r->man.length) {
            ota_rec_t rec = j->cur;
            rec.arg = r->received;
            if (!ota_journal_append(f, j, &rec)) return OTA_RX_FLASH;
        }
    }

    if (r->received < r->man.length) return OTA_RX_OK;

    /* All in: parse now (header + trailer, cheap), hash in the background. */
    if (ota_image_parse(f, OTA_MEM_NOR, OTA_NOR_STAGING, &r->info) != OTA_IMG_OK ||
        r->info.total_size != r->man.length) {
        stop(r);
        record_idle(f, j);
        return OTA_RX_BAD_IMAGE;
    }
    ota_verify_begin(&r->vj, OTA_MEM_NOR, OTA_NOR_STAGING, &r->info, r->man.length);
    r->phase = OTA_RXP_VERIFYING;
    return OTA_RX_OK;
}

ota_rx_result_t ota_recv_poll(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint8_t board_id) {
    if (!r->active) return OTA_RX_OK;
    if (r->phase == OTA_RXP_MANIFEST) {
        if (store_manifest(f, j, r)) return OTA_RX_OK;
        stop(r);
        return OTA_RX_FLASH;
    }
    if (r->phase == OTA_RXP_ERASING) {
        if (ota_nor_erasing(f)) return OTA_RX_OK;
        if (r->erase_at >= r->erase_end) {
            r->phase = OTA_RXP_DATA;
            return OTA_RX_OK;
        }
        uint32_t left = r->erase_end - r->erase_at;
        uint32_t size = ((r->erase_at % 0x10000u) == 0 && left >= 0x10000u) ? 0x10000u : OTA_NOR_SECTOR;
        if (!ota_nor_erase_begin(f, OTA_NOR_STAGING + r->erase_at, size)) {
            stop(r);   /* RECEIVING stays: a BEGIN or a reset resumes */
            return OTA_RX_FLASH;
        }
        r->erase_at += size;
        return OTA_RX_OK;
    }
    if (r->phase == OTA_RXP_VERIFYING) {
        ota_img_result_t res;
        uint8_t file_sha[32];
        if (!ota_verify_step(f, &r->vj, &r->info, &res, file_sha)) return OTA_RX_OK;
        stop(r);
        if (res != OTA_IMG_OK || memcmp(file_sha, r->man.sha256, 32) != 0 ||
            ota_app_mark_staged_info(f, j, &r->info, board_id) != OTA_R_NONE) {
            record_idle(f, j);
            return OTA_RX_BAD_IMAGE;
        }
        return OTA_RX_DONE;
    }
    return OTA_RX_OK;
}

bool ota_recv_abort(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r) {
    stop(r);
    uint8_t s = j->cur.state;
    if (busy_state(s)) return false;
    if (s != OTA_ST_RECEIVING && s != OTA_ST_STAGED && s != OTA_ST_BACKUP_READY) return true;
    ota_rec_t rec = ota_journal_next(j, OTA_ST_IDLE);
    return ota_journal_append(f, j, &rec);
}

const char *ota_rx_result_name(ota_rx_result_t r) {
    switch (r) {
    case OTA_RX_OK:             return "OK";
    case OTA_RX_DONE:           return "DONE";
    case OTA_RX_BAD_MANIFEST:   return "BAD_MANIFEST";
    case OTA_RX_WRONG_BOARD:    return "WRONG_BOARD";
    case OTA_RX_TOO_BIG:        return "TOO_BIG";
    case OTA_RX_OLD_BOOTLOADER: return "OLD_BOOTLOADER";
    case OTA_RX_BUSY:           return "BUSY";
    case OTA_RX_NOT_STARTED:    return "NOT_STARTED";
    case OTA_RX_BAD_OFFSET:     return "BAD_OFFSET";
    case OTA_RX_FLASH:          return "FLASH";
    case OTA_RX_BAD_IMAGE:      return "BAD_IMAGE";
    case OTA_RX_WAIT:           return "WAIT";
    }
    return "?";
}
