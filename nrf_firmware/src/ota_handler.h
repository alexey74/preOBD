// ota_handler.h -- relay for main-MCU firmware updates (OTA_PLAN.md §7, M2).
//
// The nRF holds no image: OTA Data writes become 0x20 DATA frames, OTA
// Control writes 0x20 BEGIN/END/ABORT/QUERY frames, and the MCU's 0x21 STATUS
// frames become OTA Control notifies, to the central that sent BEGIN. Byte
// formats: ble_gatt_defs.h (PREOBD_OTA_*). Also answers the MCU's LINK_CHECK,
// and pulses the MCU's reset line on RESET_MCU when the MCU has gone quiet.

#ifndef OTA_HANDLER_H
#define OTA_HANDLER_H

#include <stdint.h>

void otaHandlerInit();

// loop(): the binding's expiry, LINK_OK, the RESET_MCU pulse.
void otaHandlerPoll();

// A 0x21 frame from the MCU (loop() context, from uart_bridge).
void otaHandlerOnHostFrame(const uint8_t* payload, uint16_t len);

#endif // OTA_HANDLER_H
