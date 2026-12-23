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
// next=<n>", "UPDATE DONE" or "UPDATE ERROR <reason> next=<n>", where <n> is
// the offset to send next; false on error.
bool otaDataBase64(uint32_t offset, const char* b64, Print& out);

// SYSTEM UPDATE ABORT: drop a transfer or a staged image.
bool otaAbort(Print& out);

// SYSTEM UPDATE INSTALL CONFIRM: back up the config, record the request.
// True if the caller should now reset into the bootloader.
bool otaRequestInstall(Print& out);

#endif // INCLUDE_OTA
#endif // OTA_UPDATE_H
