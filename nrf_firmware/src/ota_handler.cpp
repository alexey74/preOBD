// ota_handler.cpp -- see ota_handler.h.
//
// One transfer, one central (§7.2): the central that sent BEGIN is bound.
// Another central's OTA writes get a BUSY notify from here, without reaching
// the MCU, until the bound one has been disconnected for 30 s. The same
// device coming back on a new connection (same peer address) takes the
// binding straight back, so a dropped link resumes at once.
//
// Contexts: the write callbacks run on the SoftDevice event task; the poll
// and host frames on loop(). Shared state is a few words, written whole.

#include "ota_handler.h"

#include <Arduino.h>
#include <string.h>

#include <bluefruit.h>

#include "ble_gatt_defs.h"
#include "ble_services.h"
#include "board_pins.h"
#include "frame_codec.h"
#include "uart_bridge.h"
#include "uuid_util.h"

namespace {

BLECharacteristic g_otaCtrl;
BLECharacteristic g_otaData;

constexpr uint32_t kBindHoldMs   = 30000;  // the bound central's grace after it goes
constexpr uint32_t kMcuSilentMs  = 10000;  // RESET_MCU needs the MCU this quiet
constexpr uint32_t kResetPulseMs = 100;

// The binding.
volatile bool     g_bound = false;     // a central holds the transfer
volatile bool     g_gone = false;      // ...and has disconnected, at g_goneMs
volatile uint16_t g_boundConn = 0;
uint32_t          g_goneMs = 0;
ble_gap_addr_t    g_boundAddr;

// Requests from the BLE task, served from loop().
volatile bool     g_linkOkPending = false;
volatile bool     g_resetReq = false;
volatile uint16_t g_resetConn = 0;
bool              g_resetActive = false;
uint32_t          g_resetStartMs = 0;

bool connected(uint16_t h) {
    BLEConnection* c = Bluefruit.Connection(h);
    return c && c->connected();
}

void notifyTo(uint16_t h, const uint8_t* p, uint16_t n) {
    if (connected(h) && g_otaCtrl.notifyEnabled(h)) g_otaCtrl.notify(h, p, n);
}

// A STATUS of the nRF's own (state 0xFF: not the MCU's journal).
void nrfStatus(uint16_t h, uint8_t op, uint8_t code) {
    const uint8_t st[PREOBD_OTA_STATUS_SIZE] = { PREOBD_OTA_MSG_STATUS, op, 0xFF, code, 0, 0, 0, 0, 0 };
    notifyTo(h, st, sizeof st);
}

bool sameDevice(uint16_t h) {
    BLEConnection* c = Bluefruit.Connection(h);
    if (!c) return false;
    ble_gap_addr_t a = c->getPeerAddr();
    return a.addr_type == g_boundAddr.addr_type && memcmp(a.addr, g_boundAddr.addr, 6) == 0;
}

// The handle and the address: another device can get the bound handle before
// otaHandlerPoll notices the disconnect.
bool holdsBinding(uint16_t h) { return g_bound && !g_gone && g_boundConn == h && sameDevice(h); }

void bind(uint16_t h) {
    BLEConnection* c = Bluefruit.Connection(h);
    if (c) g_boundAddr = c->getPeerAddr();
    g_boundConn = h;
    g_gone = false;
    g_bound = true;
}

// May connection `h` send this op? BEGIN binds it when nobody else holds
// the transfer; the bound device coming back re-binds on any op.
bool admit(uint16_t h, uint8_t op) {
    if (holdsBinding(h)) return true;
    if (g_bound && g_gone && sameDevice(h)) { bind(h); return true; }
    const bool free = !g_bound || (g_gone && millis() - g_goneMs >= kBindHoldMs);
    if (!free) {
        nrfStatus(h, op, PREOBD_OTA_BUSY);
        return false;
    }
    if (op == PREOBD_OTA_OP_BEGIN) bind(h);
    else g_bound = false;   // an expired binding: clear it, pass the op on
    return true;
}

void otaCtrlWrite(uint16_t h, BLECharacteristic*, uint8_t* data, uint16_t len) {
    if (!data || len < 1) return;
    const uint8_t op = data[0];
    if (op == PREOBD_OTA_OP_RESET_MCU) {
        g_resetConn = h;
        g_resetReq = true;   // judged and pulsed from loop()
        return;
    }
    const bool known = (op == PREOBD_OTA_OP_BEGIN && len == 1 + 64) ||
                       ((op == PREOBD_OTA_OP_END || op == PREOBD_OTA_OP_ABORT ||
                         op == PREOBD_OTA_OP_QUERY) && len == 1);
    if (!known) { nrfStatus(h, op, PREOBD_OTA_BAD_REQUEST); return; }
    if (!admit(h, op)) return;
    if (!uartBridgeSendFrame(FRAME_TYPE_OTA_DATA, data, len)) nrfStatus(h, op, PREOBD_OTA_NO_LINK);
}

void otaDataWrite(uint16_t h, BLECharacteristic*, uint8_t* data, uint16_t len) {
    if (!data || len < 5 || len > FRAME_MAX_PAYLOAD - 1) return;
    if (!admit(h, PREOBD_OTA_OP_DATA)) return;
    // BLE task only, so one static buffer is enough. A frame that doesn't fit
    // the UART queue is dropped: the MCU reports the gap (OUT_OF_ORDER), or
    // the client's timeout sends QUERY, and it resends from there.
    static uint8_t frame[FRAME_MAX_PAYLOAD];
    frame[0] = PREOBD_OTA_OP_DATA;
    memcpy(frame + 1, data, len);
    uartBridgeSendFrame(FRAME_TYPE_OTA_DATA, frame, len + 1);
}

} // namespace

void otaHandlerInit() {
    // Extended Service is owned by extended_service.cpp; see main.cpp.
    // BLEUuid stores a pointer, not a copy -- give each UUID its own
    // persistent backing buffer. See ble_services.cpp for the full story.
    static uint8_t kOtaCtrlUuid[16];
    static uint8_t kOtaDataUuid[16];

    if (parseUuid128(PREOBD_CHAR_OTA_CTRL_UUID, kOtaCtrlUuid)) {
        g_otaCtrl = BLECharacteristic(kOtaCtrlUuid);
    }
    g_otaCtrl.setProperties(CHR_PROPS_WRITE | CHR_PROPS_NOTIFY);
    g_otaCtrl.setPermission(SECMODE_OPEN, SECMODE_OPEN);
    g_otaCtrl.setMaxLen(70);   // BEGIN: op + the 64-byte manifest
    g_otaCtrl.setWriteCallback(otaCtrlWrite);
    g_otaCtrl.begin();

    if (parseUuid128(PREOBD_CHAR_OTA_DATA_UUID, kOtaDataUuid)) {
        g_otaData = BLECharacteristic(kOtaDataUuid);
    }
    g_otaData.setProperties(CHR_PROPS_WRITE_WO_RESP);
    g_otaData.setPermission(SECMODE_OPEN, SECMODE_OPEN);
    g_otaData.setMaxLen(FRAME_MAX_PAYLOAD - 1);   // offset + bytes, plus the op in the frame
    g_otaData.setWriteCallback(otaDataWrite);
    g_otaData.begin();
}

void otaHandlerOnHostFrame(const uint8_t* p, uint16_t len) {
    if (!p || len < 1) return;
    if (p[0] == PREOBD_OTA_MSG_LINK_CHECK) {
        g_linkOkPending = true;   // answered from otaHandlerPoll (same task)
        return;
    }
    if (p[0] != PREOBD_OTA_MSG_STATUS || len != PREOBD_OTA_STATUS_SIZE) return;
    if (g_bound && !g_gone) notifyTo(g_boundConn, p, len);
    else bleServicesNotifyAll(g_otaCtrl, p, len);   // nobody bound: whoever listens
}

void otaHandlerPoll() {
    const uint32_t now = millis();

    // The bound central left: start its grace period (ground truth, polled).
    if (g_bound && !g_gone && !connected(g_boundConn)) {
        g_goneMs = now;
        g_gone = true;
    }

    if (g_linkOkPending) {
        const uint8_t ok[1] = { PREOBD_OTA_OP_LINK_OK };
        if (uartBridgeSendSmallFrame(FRAME_TYPE_OTA_DATA, ok, sizeof ok)) g_linkOkPending = false;
    }

    if (g_resetReq) {
        g_resetReq = false;
        const uint16_t h = g_resetConn;
#ifdef PIN_NRF_MCU_RESET
        const uint32_t last = uartBridgeLastHostFrameMs();
        const bool silent = last == 0 ? now >= kMcuSilentMs : now - last >= kMcuSilentMs;
        if (silent && !g_resetActive) {
            pinMode(PIN_NRF_MCU_RESET, OUTPUT);
            digitalWrite(PIN_NRF_MCU_RESET, LOW);
            g_resetActive = true;
            g_resetStartMs = now;
            nrfStatus(h, PREOBD_OTA_OP_RESET_MCU, PREOBD_OTA_RESET_SENT);
        } else {
            nrfStatus(h, PREOBD_OTA_OP_RESET_MCU, PREOBD_OTA_REFUSED);
        }
#else
        nrfStatus(h, PREOBD_OTA_OP_RESET_MCU, PREOBD_OTA_REFUSED);
#endif
    }
#ifdef PIN_NRF_MCU_RESET
    if (g_resetActive && now - g_resetStartMs >= kResetPulseMs) {
        pinMode(PIN_NRF_MCU_RESET, INPUT);   // release: the MCU's pull-up takes it high
        g_resetActive = false;
    }
#endif
}
