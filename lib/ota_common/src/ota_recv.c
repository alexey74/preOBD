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

bool ota_recv_resume(const ota_flash_t *f, const ota_journal_t *j, ota_recv_t *r) {
    uint8_t raw[OTA_MANIFEST_SIZE];
    r->active = false;
    if (j->cur.state != OTA_ST_RECEIVING) return false;
    f->nor_read(f->ctx, OTA_NOR_MANIFEST, raw, sizeof raw);
    if (!ota_manifest_parse(raw, &r->man) || memcmp(r->man.sha256, j->cur.hash_a, 8) != 0 ||
        j->cur.arg > r->man.length || (j->cur.arg % OTA_RECV_COMMIT) != 0) {
        return false;
    }
    r->received = j->cur.arg;
    r->active = true;
    return true;
}

ota_rx_result_t ota_recv_begin(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                               const uint8_t manifest[OTA_MANIFEST_SIZE],
                               uint8_t board_id, uint16_t bootloader_version) {
    ota_manifest_t m;
    uint8_t back[OTA_MANIFEST_SIZE];
    if (!ota_manifest_parse(manifest, &m)) return OTA_RX_BAD_MANIFEST;
    if (m.board_id != board_id) return OTA_RX_WRONG_BOARD;
    if (m.length > OTA_SLOT_SIZE) return OTA_RX_TOO_BIG;
    if (m.min_bootloader > bootloader_version) return OTA_RX_OLD_BOOTLOADER;
    if (busy_state(j->cur.state)) return OTA_RX_BUSY;

    /* The same image, interrupted: carry on from the last commit. */
    if (ota_recv_resume(f, j, r) && memcmp(r->man.sha256, m.sha256, 32) == 0 &&
        r->man.length == m.length) {
        return OTA_RX_OK;
    }

    r->active = false;
    if (!f->nor_erase(f->ctx, OTA_NOR_MANIFEST, OTA_NOR_SECTOR) ||
        !f->nor_program(f->ctx, OTA_NOR_MANIFEST, manifest, OTA_MANIFEST_SIZE)) {
        return OTA_RX_FLASH;
    }
    f->nor_read(f->ctx, OTA_NOR_MANIFEST, back, sizeof back);
    if (memcmp(back, manifest, sizeof back) != 0) return OTA_RX_FLASH;

    ota_rec_t rec = ota_journal_next(j, OTA_ST_RECEIVING);
    memcpy(rec.hash_a, m.sha256, 8);
    memset(rec.hash_b, 0, 8);
    rec.arg = 0;
    if (!ota_journal_append(f, j, &rec)) return OTA_RX_FLASH;
    r->man = m;
    r->received = 0;
    r->active = true;
    return OTA_RX_OK;
}

static bool hash_matches(const ota_flash_t *f, const ota_recv_t *r) {
    ota_sha256_t c;
    uint8_t buf[256], out[32];
    ota_sha256_init(&c);
    for (uint32_t o = 0; o < r->man.length; o += sizeof buf) {
        uint32_t n = r->man.length - o < sizeof buf ? r->man.length - o : sizeof buf;
        f->nor_read(f->ctx, OTA_NOR_STAGING + o, buf, n);
        ota_sha256_update(&c, buf, n);
        if ((o & 0x3FFFu) == 0) ota_kick(f);
    }
    ota_sha256_final(&c, out);
    return memcmp(out, r->man.sha256, 32) == 0;
}

ota_rx_result_t ota_recv_data(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint32_t offset, const uint8_t *data, uint32_t len,
                              uint8_t board_id) {
    if (!r->active || j->cur.state != OTA_ST_RECEIVING) return OTA_RX_NOT_STARTED;
    if (offset != r->received) return OTA_RX_BAD_OFFSET;
    if (len > r->man.length - r->received) return OTA_RX_TOO_BIG;

    while (len) {
        uint32_t at = r->received;
        /* Erase each 4 KB sector as the data reaches it (a resume restarts at
         * a 64 KB commit, so the partly written sector is erased again). */
        if ((at % OTA_NOR_SECTOR) == 0 &&
            !f->nor_erase(f->ctx, OTA_NOR_STAGING + at, OTA_NOR_SECTOR)) {
            return OTA_RX_FLASH;
        }
        uint32_t n = OTA_NOR_SECTOR - (at % OTA_NOR_SECTOR);
        if (n > len) n = len;
        uint8_t back[256];
        for (uint32_t o = 0; o < n; o += sizeof back) {
            uint32_t m = n - o < sizeof back ? n - o : sizeof back;
            if (!f->nor_program(f->ctx, OTA_NOR_STAGING + at + o, data + o, m)) return OTA_RX_FLASH;
            f->nor_read(f->ctx, OTA_NOR_STAGING + at + o, back, m);
            if (memcmp(back, data + o, m) != 0) return OTA_RX_FLASH;
        }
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

    r->active = false;
    if (!hash_matches(f, r)) {
        ota_rec_t rec = ota_journal_next(j, OTA_ST_IDLE);
        ota_journal_append(f, j, &rec);
        return OTA_RX_BAD_IMAGE;
    }
    if (ota_app_mark_staged(f, j, board_id) != OTA_R_NONE) {
        ota_rec_t rec = ota_journal_next(j, OTA_ST_IDLE);
        ota_journal_append(f, j, &rec);
        return OTA_RX_BAD_IMAGE;
    }
    return OTA_RX_DONE;
}

bool ota_recv_abort(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r) {
    r->active = false;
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
    }
    return "?";
}
