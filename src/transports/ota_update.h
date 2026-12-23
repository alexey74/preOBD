/*
 * ota_update.h - main-MCU firmware update, the app's side (OTA_PLAN.md §6).
 *
 * The bootloader (bootloader/) installs and rolls back; this module does the
 * rest, through lib/ota_common: receives firmware.ota into the NOR staging
 * slot, copies the running image to the backup slot in the background,
 * confirms a newly installed image once it has run for a while, and asks the
 * bootloader to install. SYSTEM UPDATE is its CLI (cmd_system.cpp).
 */
#ifndef OTA_UPDATE_H
#define OTA_UPDATE_H

#include <Arduino.h>

#if INCLUDE_OTA

// setup(), once the watchdog runs: finds the NOR, reads the journal, reports
// what the bootloader did on the way here.
void otaBegin();

// loop(), in every mode: confirms a new image after its first 30 s, and
// copies the backup a piece at a time.
void otaLoop();

// SYSTEM UPDATE STATUS.
void otaPrintStatus(Print& out);

// SYSTEM UPDATE DATA <offset> <base64>: bytes of firmware.ota at `offset`
// (the manifest is bytes 0-63), base64 encoded. Prints one line, "UPDATE OK
// next=<n>", "UPDATE WAIT next=<n>" or "UPDATE ERROR <reason> next=<n>",
// where <n> is the offset to send next; false on error. The end shows in
// STATUS once the background check is done.
bool otaDataBase64(uint32_t offset, const char* b64, Print& out);

// SYSTEM UPDATE ABORT: drop a transfer or a staged image.
bool otaAbort(Print& out);

// SYSTEM UPDATE INSTALL CONFIRM: back up the config, record the request.
// True if the caller should now reset into the bootloader.
bool otaRequestInstall(Print& out);

// The nRF link (OTA_PLAN.md §7, M2): `send` puts one frame on it, false if it
// can't right now (retried from otaLoop). Set once at setup when the framed
// transport is in the image; without it there's no BLE staging and no link
// check.
typedef bool (*OtaFrameSender)(void* link, uint8_t type, const uint8_t* p, uint16_t n);
void otaSetFramedLink(void* link, OtaFrameSender send);

// A 0x20 frame from the nRF: one op (ble_gatt_defs.h PREOBD_OTA_OP_*).
void otaHandleFrame(const uint8_t* p, uint16_t n);

#endif // INCLUDE_OTA
#endif // OTA_UPDATE_H
