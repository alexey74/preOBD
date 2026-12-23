/*
 * ota_journal.h - the OTA state journal in SPI NOR (OTA_PLAN.md §5.2, §5.3).
 *
 * Append-only 32-byte records in two 4 KB NOR sectors used ping-pong. Every
 * record carries the whole state, so the last valid record (highest sequence
 * number, CRC32 good) IS the state; a record torn by a power cut fails its CRC
 * and is ignored. When the active sector is full the next record goes to the
 * other sector, which is erased first; the old one keeps the previous state
 * until then, so a cut during that erase loses nothing.
 */
#ifndef OTA_JOURNAL_H
#define OTA_JOURNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_flash.h"
#include "ota_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_ST_IDLE = 0,           /* nothing in progress; arg = last refusal (ota_reason_t) */
    OTA_ST_CONFIRMED,          /* app: the image hash_a confirmed itself                 */
    OTA_ST_RECEIVING,          /* app: receiving hash_a, arg = committed offset          */
    OTA_ST_STAGED,             /* app: hash_a received and verified in staging           */
    OTA_ST_BACKUP_READY,       /* app: running image hash_b copied to backup and verified */
    OTA_ST_INSTALL_REQUESTED,  /* app: SYSTEM UPDATE INSTALL; config backed up           */
    OTA_ST_INSTALLING,         /* bootloader: copying hash_a in; k = next sector index   */
    OTA_ST_TESTING,            /* bootloader: hash_a installed; n = boots used so far    */
    OTA_ST_ROLLBACK,           /* bootloader: restoring backup; k = next index, n = restore config, arg = cause */
    OTA_ST_ROLLED_BACK,        /* bootloader: backup hash_a restored; arg = cause        */
    OTA_ST_COUNT
} ota_state_t;

/* Why the bootloader refused an install or rolled back (record arg). */
typedef enum {
    OTA_R_NONE = 0,
    OTA_R_STAGING_INVALID,     /* staged image missing or corrupt                        */
    OTA_R_WRONG_BOARD,         /* staged image is for another board                      */
    OTA_R_BACKUP_INVALID,      /* backup missing, corrupt or not the running image       */
    OTA_R_INSTALL_FAILED,      /* copy or verify of the new image failed                 */
    OTA_R_NOT_CONFIRMED,       /* new image used its test boots without confirming       */
    OTA_R_APP_INVALID,         /* the app slot was corrupt at boot                       */
    OTA_R_ROLLBACK_FAILED,     /* the backup couldn't be restored; kept what was there   */
} ota_reason_t;

typedef struct {
    uint32_t seq;
    uint8_t  state;     /* ota_state_t */
    uint8_t  n;
    uint16_t k;
    uint32_t arg;
    uint8_t  hash_a[8]; /* SHA-256 prefix of the image the state is about */
    uint8_t  hash_b[8]; /* SHA-256 prefix of the running/backup image      */
} ota_rec_t;

/* arg of INSTALL_REQUESTED, carried by the bootloader (v2 on) into INSTALLING
 * and TESTING: the firmware that asked had a live nRF link, so the new one
 * confirms only once it has one too (OTA_PLAN.md M2, D2). A v1 bootloader
 * drops it, and the new firmware then confirms on time alone. */
#define OTA_ARG_NEEDS_LINK 0x1u

typedef struct {
    ota_rec_t cur;      /* current state (IDLE, seq 0 if the journal is empty) */
    uint32_t  active;   /* NOR address of the sector holding cur              */
    uint16_t  next;     /* next free record slot in the active sector         */
} ota_journal_t;

#define OTA_JOURNAL_REC_SIZE   32u
#define OTA_JOURNAL_SLOTS      (OTA_NOR_SECTOR / OTA_JOURNAL_REC_SIZE)

void ota_journal_load(const ota_flash_t *f, ota_journal_t *j);

/*
 * Append `rec` as the new state (its seq is assigned). Reads back to verify.
 * Returns false if the record couldn't be written; the state is then
 * unchanged, in RAM and in flash.
 */
bool ota_journal_append(const ota_flash_t *f, ota_journal_t *j, const ota_rec_t *rec);

/* Convenience: a record with just a state, and hashes/args copied from cur. */
ota_rec_t ota_journal_next(const ota_journal_t *j, ota_state_t state);

/* Names for status output ("STAGED", "NOT_CONFIRMED", ...). */
const char *ota_state_name(uint8_t state);
const char *ota_reason_name(uint32_t reason);

#ifdef __cplusplus
}
#endif

#endif /* OTA_JOURNAL_H */
