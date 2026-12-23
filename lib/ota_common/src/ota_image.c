/*
 * ota_image.c - parse and verify MCUboot-format images (see ota_image.h).
 */
#include "ota_image.h"

#include <string.h>

#include "ota_hash.h"
#include "ota_layout.h"

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Walk the TLVs in [start, end), the area's 4-byte info header excluded. */
static ota_img_result_t walk_tlvs(const ota_flash_t *f, ota_mem_t mem, uint32_t start,
                                  uint32_t end, ota_image_info_t *info, bool *has_sha) {
    uint32_t p = start;
    while (p + 4 <= end) {
        uint8_t t[4];
        ota_read(f, mem, p, t, 4);
        uint16_t type = rd16(t), len = rd16(t + 2);
        if (p + 4 + len > end) return OTA_IMG_BAD_TLV;
        if (type == OTA_TLV_SHA256 && len == 32) {
            ota_read(f, mem, p + 4, info->sha256, 32);
            *has_sha = true;
        } else if (type == OTA_TLV_BOARD_ID && len >= 1) {
            ota_read(f, mem, p + 4, &info->board_id, 1);
            info->has_board_id = true;
        } else if (type == OTA_TLV_GIT_HASH && len >= 1) {
            ota_read(f, mem, p + 4, info->git_hash, len > 8 ? 8 : len);
        }
        p += 4u + len;
    }
    return p == end ? OTA_IMG_OK : OTA_IMG_BAD_TLV;
}

ota_img_result_t ota_image_parse(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                 ota_image_info_t *info) {
    memset(info, 0, sizeof *info);
    uint8_t h[32];
    ota_read(f, mem, base, h, sizeof h);
    if (rd32(h) != OTA_IMAGE_MAGIC) return OTA_IMG_NO_MAGIC;

    uint16_t hdr = rd16(h + 8);
    uint16_t prot = rd16(h + 10);
    uint32_t isz = rd32(h + 12);
    if (hdr != OTA_HDR_SIZE) return OTA_IMG_BAD_HEADER;
    if (isz < 8 || isz > OTA_SLOT_SIZE) return OTA_IMG_TOO_BIG;
    info->img_size = isz;
    info->ver_major = h[20];
    info->ver_minor = h[21];
    info->ver_revision = rd16(h + 22);
    info->ver_build = rd32(h + 24);

    uint32_t off = hdr + isz;
    bool has_sha = false;
    uint8_t t[4];
    if (prot) {
        if (off + prot > OTA_SLOT_SIZE) return OTA_IMG_TOO_BIG;
        ota_read(f, mem, base + off, t, 4);
        if (rd16(t) != OTA_TLV_PROT_MAGIC || rd16(t + 2) != prot) return OTA_IMG_BAD_TLV;
        ota_img_result_t r = walk_tlvs(f, mem, base + off + 4, base + off + prot, info, &has_sha);
        if (r != OTA_IMG_OK) return r;
        if (has_sha) return OTA_IMG_BAD_TLV;   /* the hash is never protected */
        off += prot;
    }
    info->hashed_size = off;

    if (off + 4 > OTA_SLOT_SIZE) return OTA_IMG_TOO_BIG;
    ota_read(f, mem, base + off, t, 4);
    uint16_t tot = rd16(t + 2);
    if (rd16(t) != OTA_TLV_INFO_MAGIC || tot < 4) return OTA_IMG_BAD_TLV;
    if (off + tot > OTA_SLOT_SIZE) return OTA_IMG_TOO_BIG;
    ota_img_result_t r = walk_tlvs(f, mem, base + off + 4, base + off + tot, info, &has_sha);
    if (r != OTA_IMG_OK) return r;
    if (!has_sha) return OTA_IMG_NO_HASH;
    info->total_size = off + tot;

    /* The vector table: initial SP in SRAM or CCM, reset handler (Thumb) in
     * the app slot. Catches an image linked for another address. */
    uint8_t v[8];
    ota_read(f, mem, base + hdr, v, 8);
    uint32_t sp = rd32(v), rv = rd32(v + 4);
    bool sp_ok = (sp > OTA_SRAM_START && sp <= OTA_SRAM_END) ||
                 (sp > OTA_CCM_START && sp <= OTA_CCM_END);
    uint32_t pc = rv & ~1u;
    bool rv_ok = (rv & 1u) && pc >= OTA_APP_VECTOR_ADDR && pc < OTA_APP_SLOT_ADDR + hdr + isz;
    if (!sp_ok || !rv_ok) return OTA_IMG_BAD_VECTORS;
    return OTA_IMG_OK;
}

ota_img_result_t ota_image_verify(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                  const ota_image_info_t *info) {
    ota_sha256_t c;
    ota_sha256_init(&c);
    uint8_t buf[256];
    for (uint32_t o = 0; o < info->hashed_size; o += sizeof buf) {
        uint32_t n = info->hashed_size - o;
        if (n > sizeof buf) n = sizeof buf;
        ota_read(f, mem, base + o, buf, n);
        ota_sha256_update(&c, buf, n);
        if ((o & 0x3FFFu) == 0) ota_kick(f);
    }
    uint8_t d[32];
    ota_sha256_final(&c, d);
    return memcmp(d, info->sha256, 32) == 0 ? OTA_IMG_OK : OTA_IMG_HASH_MISMATCH;
}

ota_img_result_t ota_image_check(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                 ota_image_info_t *info) {
    ota_img_result_t r = ota_image_parse(f, mem, base, info);
    return r != OTA_IMG_OK ? r : ota_image_verify(f, mem, base, info);
}

void ota_verify_begin(ota_verify_job_t *v, ota_mem_t mem, uint32_t base,
                      const ota_image_info_t *info, uint32_t extra_len) {
    v->mem = mem;
    v->base = base;
    v->off = 0;
    v->hashed_size = info->hashed_size;
    v->extra_len = extra_len;
    ota_sha256_init(&v->img);
    ota_sha256_init(&v->extra);
}

bool ota_verify_step(const ota_flash_t *f, ota_verify_job_t *v, const ota_image_info_t *info,
                     ota_img_result_t *result, uint8_t extra_out[32]) {
    uint32_t end = v->hashed_size > v->extra_len ? v->hashed_size : v->extra_len;
    uint32_t stop = v->off + OTA_STEP_BYTES < end ? v->off + OTA_STEP_BYTES : end;
    uint8_t buf[256];
    while (v->off < stop) {
        uint32_t n = stop - v->off < sizeof buf ? stop - v->off : sizeof buf;
        ota_read(f, v->mem, v->base + v->off, buf, n);
        if (v->off < v->hashed_size) {
            uint32_t k = v->hashed_size - v->off < n ? v->hashed_size - v->off : n;
            ota_sha256_update(&v->img, buf, k);
        }
        if (v->off < v->extra_len) {
            uint32_t k = v->extra_len - v->off < n ? v->extra_len - v->off : n;
            ota_sha256_update(&v->extra, buf, k);
        }
        v->off += n;
    }
    if (v->off < end) return false;
    uint8_t d[32];
    ota_sha256_final(&v->img, d);
    *result = memcmp(d, info->sha256, 32) == 0 ? OTA_IMG_OK : OTA_IMG_HASH_MISMATCH;
    if (v->extra_len && extra_out) ota_sha256_final(&v->extra, extra_out);
    return true;
}
