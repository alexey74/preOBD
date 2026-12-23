/*
 * ota_recv.h - receiving firmware.ota into the NOR staging slot (OTA_PLAN.md
 * §4, §6). Transport-neutral: USB staging (SYSTEM UPDATE DATA) and the BLE
 * receiver (M2) both feed it bytes at offsets.
 *
 * firmware.ota = a 64-byte manifest + the image. The manifest is checked
 * before any byte is written and kept at OTA_NOR_MANIFEST, so a transfer cut
 * by a reset resumes: RECEIVING(arg = committed offset) is recorded every
 * 64 KB.
 *
 * Nothing here blocks for long: the app calls it from its loop.
 *  - begin checks the manifest and returns; ota_recv_poll then stores it
 *    (a background erase), records RECEIVING and erases the rest of the
 *    staging slot, one erase per call. A resume skips the manifest. Data
 *    meanwhile gets WAIT.
 *  - data only programs (and reads back) what it is given.
 *  - after the last byte, ota_recv_poll hashes OTA_STEP_BYTES per call: the
 *    manifest's SHA-256 over the file and the image's own, in one pass. Then
 *    STAGED is recorded and poll reports DONE (or BAD_IMAGE) once.
 */
#ifndef OTA_RECV_H
#define OTA_RECV_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"
#include "ota_image.h"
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
    OTA_RX_WAIT,             /* erasing or checking: send again later, at .received */
} ota_rx_result_t;

typedef enum {
    OTA_RXP_IDLE = 0,
    OTA_RXP_MANIFEST,        /* storing the manifest, then recording RECEIVING   */
    OTA_RXP_ERASING,         /* clearing the staging slot ahead of the data      */
    OTA_RXP_DATA,            /* taking bytes                                     */
    OTA_RXP_VERIFYING,       /* all bytes in, hashing                            */
} ota_rx_phase_t;

typedef struct {
    bool             active;    /* a transfer is under way (phase != IDLE) */
    uint8_t          phase;     /* ota_rx_phase_t                          */
    ota_manifest_t   man;
    uint32_t         received;  /* image bytes written and verified so far */
    uint32_t         erase_at, erase_end;
    bool             erase_started;          /* the manifest sector's erase */
    uint8_t          raw[64];   /* the manifest as received (OTA_MANIFEST_SIZE) */
    ota_image_info_t info;      /* the staged image, while verifying       */
    ota_verify_job_t vj;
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
 * Must be r->received; anything else is refused with OTA_RX_BAD_OFFSET.
 * OTA_RX_WAIT while erasing or verifying. The last byte starts verifying and
 * returns OTA_RX_OK: ota_recv_poll reports the outcome. */
ota_rx_result_t ota_recv_data(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint32_t offset, const uint8_t *data, uint32_t len,
                              uint8_t board_id);

/* Background work, one short step per call: an erase started or found done,
 * or OTA_STEP_BYTES hashed. Returns OTA_RX_OK normally; once, when a
 * transfer ends: OTA_RX_DONE (STAGED recorded), OTA_RX_BAD_IMAGE (IDLE
 * recorded) or OTA_RX_FLASH (an erase failed; the transfer stops, resumable). */
ota_rx_result_t ota_recv_poll(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r,
                              uint8_t board_id);

/* Drop a transfer or a staged image: records IDLE. Refused (false) once an
 * install has been requested. The caller makes sure no erase is running. */
bool ota_recv_abort(const ota_flash_t *f, ota_journal_t *j, ota_recv_t *r);

const char *ota_rx_result_name(ota_rx_result_t r);

#ifdef __cplusplus
}
#endif

#endif /* OTA_RECV_H */
