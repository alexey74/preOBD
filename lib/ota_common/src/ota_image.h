/*
 * ota_image.h - the OTA image format: MCUboot header + payload + TLV trailer,
 * as written by `imgtool sign --header-size 0x200 --pad-header` (OTA_PLAN.md §4).
 *
 *   +0x000  header (32 B) + zero padding to 0x200
 *   +0x200  firmware.bin, vector table first (runs at OTA_APP_VECTOR_ADDR)
 *   then    protected TLV area (magic 0x6908): board id 0xA0, git hash 0xA1
 *   then    TLV area (magic 0x6907): SHA-256 0x10 of header+payload+protected
 */
#ifndef OTA_IMAGE_H
#define OTA_IMAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"
#include "ota_hash.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_IMAGE_MAGIC     0x96f3b83du
#define OTA_TLV_INFO_MAGIC  0x6907u
#define OTA_TLV_PROT_MAGIC  0x6908u
#define OTA_TLV_SHA256      0x10u
#define OTA_TLV_BOARD_ID    0xA0u
#define OTA_TLV_GIT_HASH    0xA1u

typedef struct {
    uint32_t img_size;     /* payload bytes (firmware.bin)                  */
    uint32_t hashed_size;  /* header + payload + protected TLVs             */
    uint32_t total_size;   /* everything, through the end of the TLV area   */
    uint8_t  ver_major, ver_minor;
    uint16_t ver_revision;
    uint32_t ver_build;
    uint8_t  sha256[32];   /* as stored in the TLV, not computed            */
    bool     has_board_id;
    uint8_t  board_id;
    uint8_t  git_hash[8];  /* zero-padded                                   */
} ota_image_info_t;

typedef enum {
    OTA_IMG_OK = 0,
    OTA_IMG_NO_MAGIC,       /* no image here (erased, or not ours)          */
    OTA_IMG_BAD_HEADER,     /* header size isn't 0x200                      */
    OTA_IMG_TOO_BIG,        /* doesn't fit the slot                         */
    OTA_IMG_BAD_TLV,        /* TLV areas malformed                          */
    OTA_IMG_NO_HASH,        /* no SHA-256 TLV                               */
    OTA_IMG_HASH_MISMATCH,  /* contents don't match the stored SHA-256      */
    OTA_IMG_BAD_VECTORS,    /* initial SP or reset vector implausible       */
} ota_img_result_t;

/*
 * Parse the header and TLV structure of the image at `base` in `mem`. Cheap:
 * reads the header and the trailer only, no hashing. Also checks the vector
 * table is plausible for an app at OTA_APP_VECTOR_ADDR.
 */
ota_img_result_t ota_image_parse(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                 ota_image_info_t *info);

/* Hash the image and compare with info->sha256 (from ota_image_parse). */
ota_img_result_t ota_image_verify(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                  const ota_image_info_t *info);

/* Parse, then verify. */
ota_img_result_t ota_image_check(const ota_flash_t *f, ota_mem_t mem, uint32_t base,
                                 ota_image_info_t *info);

/*
 * ota_image_verify in steps, for code that must not block. Optionally also
 * hashes the first `extra_len` bytes into a second digest (the receiver's
 * check of the manifest's SHA-256 over the whole file, in the same pass).
 */
typedef struct {
    ota_mem_t    mem;
    uint32_t     base;
    uint32_t     off;
    uint32_t     hashed_size;   /* image digest covers [0, hashed_size) */
    uint32_t     extra_len;     /* second digest covers [0, extra_len)  */
    ota_sha256_t img, extra;
} ota_verify_job_t;

void ota_verify_begin(ota_verify_job_t *v, ota_mem_t mem, uint32_t base,
                      const ota_image_info_t *info, uint32_t extra_len);

/* Hash up to OTA_STEP_BYTES. False while more remains; true when done, with
 * the image digest compared against info->sha256 into *result and, if
 * extra_len was set, the second digest in extra_out. */
bool ota_verify_step(const ota_flash_t *f, ota_verify_job_t *v, const ota_image_info_t *info,
                     ota_img_result_t *result, uint8_t extra_out[32]);

#ifdef __cplusplus
}
#endif

#endif /* OTA_IMAGE_H */
