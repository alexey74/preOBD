/*
 * ota_recv.h - receiving firmware.ota into the NOR staging slot (OTA_PLAN.md
 * §4, §6). Transport-neutral: USB staging (SYSTEM UPDATE DATA) and the BLE
 * receiver (M2) both feed it bytes at offsets.
 *
 * firmware.ota = a 64-byte manifest + the image. The manifest is checked
 * before any byte is written and kept at OTA_NOR_MANIFEST, so a transfer cut
 * by a reset resumes: RECEIVING(arg = committed offset) is recorded every
 * 64 KB. At the last byte the whole image is hashed against the manifest and
 * checked as an image (ota_app_mark_staged), then STAGED is recorded.
 */
#ifndef OTA_RECV_H
#define OTA_RECV_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"
#include "ota_journal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_MANIFEST_SIZE    64u
#define OTA_MANIFEST_VERSION 1u
#define OTA_RECV_COMMIT      0x10000u   /* RECEIVING is recorded every 64 KB */

typedef struct {
    uint8_t  board_id;
    uint32_t length;          /* image bytes after the manifest */
    uint8_t  sha256[32];      /* of the image                   */
    uint8_t  ver_major, ver_minor;
    uint16_t ver_revision;
    uint32_t ver_build;
    uint16_t min_bootloader;
} ota_manifest_t;

typedef enum {
    OTA_RX_OK = 0,           /* accepted; more expected                         */
    OTA_RX_DONE,             /* last byte in, image verified, STAGED recorded   */
    OTA_RX_BAD_MANIFEST,     /* not a firmware.ota manifest, or a newer format  */
    OTA_RX_WRONG_BOARD,      /* built for another board                         */
    OTA_RX_TOO_BIG,          /* doesn't fit the slot                            */
    OTA_RX_OLD_BOOTLOADER,   /* needs a newer bootloader than this unit has     */
    OTA_RX_BUSY,             /* an install or rollback is under way             */
    OTA_RX_NOT_STARTED,      /* data with no transfer begun                     */
    OTA_RX_BAD_OFFSET,       /* not the next expected offset (see .received)    */
    OTA_RX_FLASH,            /* NOR erase/program/verify failed                 */
    OTA_RX_BAD_IMAGE,        /* complete, but hash/format/board check failed    */
} ota_rx_result_t;

typedef struct {
    bool           active;
    ota_manifest_t man;
    uint32_t       received;  /* image bytes written and verified so far */
} ota_recv_t;

bool ota_manifest_parse(const uint8_t raw[OTA_MANIFEST_SIZE], ota_manifest_t *m);

/*
 * Start (or resume) a transfer. A RECEIVING journal for the same image (same
 * manifest at OTA_NOR_MANIFEST) resumes at its committed offset; anything else
 * starts over at 0. `bootloader_version` is this unit's (0 if unknown).
 */
ota_rx_result_t ota_recv_begin(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                               const uint8_t manifest[OTA_MANIFEST_SIZE],
                               uint8_t board_id, uint16_t bootloader_version);

/* Pick up a RECEIVING journal after a reset, without the sender: loads the
 * stored manifest and the committed offset. False if there is nothing to resume. */
bool ota_recv_resume(const ota_flash_t *f, const ota_journal_t *j, ota_recv_t *r);

/* Image bytes at `offset` (counted from the image start, after the manifest).
 * Must be r->received; anything else is refused with OTA_RX_BAD_OFFSET. */
ota_rx_result_t ota_recv_data(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint32_t offset, const uint8_t *data, uint32_t len,
                              uint8_t board_id);

/* Drop a transfer or a staged image: records IDLE. Refused (false) once an
 * install has been requested. */
bool ota_recv_abort(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r);

const char *ota_rx_result_name(ota_rx_result_t r);

#ifdef __cplusplus
}
#endif

#endif /* OTA_RECV_H */
