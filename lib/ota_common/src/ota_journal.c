/*
 * ota_journal.c - see ota_journal.h.
 *
 * Record layout (32 bytes, little-endian):
 *   0 seq u32 | 4 state u8 | 5 n u8 | 6 k u16 | 8 arg u32 |
 *   12 hash_a[8] | 20 hash_b[8] | 28 crc32 of bytes 0..27
 */
#include "ota_journal.h"

#include <string.h>

#include "ota_hash.h"
#include "ota_layout.h"

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void encode(const ota_rec_t *r, uint8_t b[OTA_JOURNAL_REC_SIZE]) {
    wr32(b, r->seq);
    b[4] = r->state;
    b[5] = r->n;
    b[6] = (uint8_t)r->k;
    b[7] = (uint8_t)(r->k >> 8);
    wr32(b + 8, r->arg);
    memcpy(b + 12, r->hash_a, 8);
    memcpy(b + 20, r->hash_b, 8);
    wr32(b + 28, ota_crc32(b, 28));
}

static bool decode(const uint8_t b[OTA_JOURNAL_REC_SIZE], ota_rec_t *r) {
    if (rd32(b + 28) != ota_crc32(b, 28)) return false;
    if (b[4] >= OTA_ST_COUNT) return false;
    r->seq = rd32(b);
    r->state = b[4];
    r->n = b[5];
    r->k = (uint16_t)(b[6] | (b[7] << 8));
    r->arg = rd32(b + 8);
    memcpy(r->hash_a, b + 12, 8);
    memcpy(r->hash_b, b + 20, 8);
    return true;
}

static bool erased(const uint8_t *b, uint32_t n) {
    while (n--) {
        if (*b++ != 0xFF) return false;
    }
    return true;
}

void ota_journal_load(const ota_flash_t *f, ota_journal_t *j) {
    static const uint32_t sectors[2] = {OTA_NOR_JOURNAL_A, OTA_NOR_JOURNAL_B};
    bool found = false;
    memset(j, 0, sizeof *j);
    j->cur.state = OTA_ST_IDLE;
    j->active = OTA_NOR_JOURNAL_A;

    uint8_t b[OTA_JOURNAL_REC_SIZE];
    for (int s = 0; s < 2; ++s) {
        for (uint32_t i = 0; i < OTA_JOURNAL_SLOTS; ++i) {
            ota_rec_t r;
            f->nor_read(f->ctx, sectors[s] + i * OTA_JOURNAL_REC_SIZE, b, sizeof b);
            if (decode(b, &r) && (!found || (int32_t)(r.seq - j->cur.seq) > 0)) {
                j->cur = r;
                j->active = sectors[s];
                found = true;
            }
        }
    }
    /* Next free slot: after the last slot that isn't erased, so a torn record
     * (neither valid nor erased) is never written over. */
    j->next = 0;
    for (uint32_t i = 0; i < OTA_JOURNAL_SLOTS; ++i) {
        f->nor_read(f->ctx, j->active + i * OTA_JOURNAL_REC_SIZE, b, sizeof b);
        if (!erased(b, sizeof b)) j->next = (uint16_t)(i + 1);
    }
}

bool ota_journal_append(const ota_flash_t *f, ota_journal_t *j, const ota_rec_t *rec) {
    ota_rec_t r = *rec;
    r.seq = j->cur.seq + 1;
    uint8_t b[OTA_JOURNAL_REC_SIZE], back[OTA_JOURNAL_REC_SIZE];
    encode(&r, b);

    for (int attempt = 0; attempt < 3; ++attempt) {
        if (j->next >= OTA_JOURNAL_SLOTS) {
            uint32_t other = j->active == OTA_NOR_JOURNAL_A ? OTA_NOR_JOURNAL_B : OTA_NOR_JOURNAL_A;
            if (!f->nor_erase(f->ctx, other, OTA_NOR_SECTOR)) return false;
            j->active = other;
            j->next = 0;
        }
        uint32_t addr = j->active + (uint32_t)j->next * OTA_JOURNAL_REC_SIZE;
        j->next++;
        f->nor_program(f->ctx, addr, b, sizeof b);
        f->nor_read(f->ctx, addr, back, sizeof back);
        if (memcmp(b, back, sizeof b) == 0) {
            j->cur = r;
            return true;
        }
    }
    return false;
}

ota_rec_t ota_journal_next(const ota_journal_t *j, ota_state_t state) {
    ota_rec_t r = j->cur;
    r.state = (uint8_t)state;
    r.n = 0;
    r.k = 0;
    r.arg = 0;
    return r;
}

const char *ota_state_name(uint8_t state) {
    static const char *const names[OTA_ST_COUNT] = {
        "IDLE", "CONFIRMED", "RECEIVING", "STAGED", "BACKUP_READY",
        "INSTALL_REQUESTED", "INSTALLING", "TESTING", "ROLLBACK", "ROLLED_BACK",
    };
    return state < OTA_ST_COUNT ? names[state] : "?";
}

const char *ota_reason_name(uint32_t reason) {
    static const char *const names[] = {
        "NONE", "STAGING_INVALID", "WRONG_BOARD", "BACKUP_INVALID", "INSTALL_FAILED",
        "NOT_CONFIRMED", "APP_INVALID", "ROLLBACK_FAILED",
    };
    return reason < sizeof names / sizeof names[0] ? names[reason] : "?";
}
