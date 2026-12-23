/*
 * ota_update.cpp - see ota_update.h.
 */
#include "ota_update.h"

#if INCLUDE_OTA

#include <string.h>

#include "../core/message_api.h"
#include "../core/watchdog.h"
#include "../outputs/applink/ble_gatt_defs.h"
#include "frame_codec.h"
#include "ota_app.h"          // lib/ota_common
#include "ota_image.h"
#include "ota_journal.h"
#include "ota_layout.h"
#include "ota_nor.h"
#include "ota_recv.h"
#include "ota_spi3.h"         // lib/ota_stm32f4

// A new image confirms itself after this long up (OTA_PLAN.md §6, D2). A
// build with -D OTA_TEST_NO_CONFIRM never does, so the bench can watch the
// bootloader roll it back after its third boot.
static const uint32_t CONFIRM_AFTER_MS = 30000UL;

// Backup pre-copy: one short step (an erase started or polled, 1 KB
// programmed, or 2 KB hashed) per loop pass, at most this often.
static const uint32_t BACKUP_STEP_MS = 2;
static const uint8_t  BACKUP_TRIES = 3;

// Two sources share one receiver (USB SYSTEM UPDATE DATA, BLE 0x20 frames).
// A transfer that moved in the last 30 s holds it against a different image.
static const uint32_t BUSY_HOLD_MS = 30000;

// BLE pacing (go-back-N, ble_gatt_defs.h): DATA frames allowed in flight,
// and how often the MCU acknowledges (well inside the window: 8 x 240 B).
static const uint8_t  BLE_WINDOW = 8;
static const uint32_t BLE_ACK_BYTES = 960;
// One OUT_OF_ORDER/WAIT per gap: the frames already in flight behind a lost
// one would each get one otherwise.
static const uint32_t BLE_REPEAT_MS = 300;

// The link check (D2): a LINK_CHECK every 10 s; the link is live if the nRF
// answered within the last 25 s.
static const uint32_t LINK_CHECK_MS = 10000;
static const uint32_t LINK_FRESH_MS = 25000;

// bootloader/ main.c bl_info, in the last 64 bytes of flash sector 1.
static const uint32_t BL_INFO_ADDR = 0x08007FC0UL;
static const uint32_t BL_INFO_MAGIC = 0x564C4250UL;   // "PBLV"

// ---- flash interface: the app only reads internal flash ----

static const ota_nor_bus_t* s_bus;

static bool intErase(void*, int) { return false; }
static bool intProgram(void*, uint32_t, const uint8_t*, uint32_t) { return false; }
static void intRead(void*, uint32_t addr, uint8_t* dst, uint32_t len) {
    memcpy(dst, (const void*)addr, len);
}
static void kick(void*) { watchdogReset(); }

// The receiver and the backup erase in the background (nor_erase_start). Any
// other NOR access first lets a running erase finish: the part ignores
// commands while busy. Rare (STATUS during an erase), and bounded by one
// erase (~45 ms for 4 KB, typically under 1 s for 64 KB).
static void waitIdle() {
    // The driver's own budget (ota_nor.c POLL_LIMIT): a 64 KB erase may take 2 s.
    for (uint32_t i = 0; i < 4000000UL && ota_nor_busy(s_bus); ++i) {
        if ((i & 1023U) == 0) watchdogReset();
    }
}
static bool norErase(void*, uint32_t addr, uint32_t size) { waitIdle(); return ota_nor_erase(s_bus, addr, size); }
static bool norProgram(void*, uint32_t addr, const uint8_t* src, uint32_t len) {
    waitIdle();
    return ota_nor_program(s_bus, addr, src, len);
}
static void norRead(void*, uint32_t addr, uint8_t* dst, uint32_t len) { waitIdle(); ota_nor_read(s_bus, addr, dst, len); }
static bool norEraseStart(void*, uint32_t addr, uint32_t size) {
    waitIdle();
    return ota_nor_erase_start(s_bus, addr, size);
}
static bool norBusy(void*) { return ota_nor_busy(s_bus); }

static const ota_flash_t kFlash = {
    nullptr, intErase, intProgram, intRead, norErase, norProgram, norRead, kick,
    norEraseStart, norBusy,
};

// ---- state ----

static bool s_ok;                 // NOR found
static uint32_t s_norId;
static uint16_t s_blVersion;      // 0: no bootloader info (an old bootloader, or none)
static ota_journal_t s_j;
static ota_rec_t s_bootRec;       // the journal as the bootloader left it
static ota_recv_t s_rx;
static uint8_t s_man[OTA_MANIFEST_SIZE];
static uint8_t s_manHave;
static ota_rx_result_t s_lastRx = OTA_RX_OK;
static ota_backup_job_t s_backup;
static uint8_t s_backupTries;
static uint32_t s_backupLastMs;
static bool s_confirmed;          // this boot confirmed a TESTING image
static uint32_t s_longestUs;      // the longest single OTA call since boot

enum : uint8_t { SRC_NONE, SRC_USB, SRC_BLE };
static uint8_t s_src;             // who started (or last resumed) the transfer
static uint32_t s_activityMs;     // when it last moved

// The nRF link.
static void* s_link;
static OtaFrameSender s_send;
static bool s_statusPending;      // a STATUS couldn't go out: retry from otaLoop
static uint8_t s_pendOp, s_pendCode;
static uint8_t s_lastWindow;
static uint32_t s_ackedNext;      // the next= last sent
static uint8_t s_framesSinceAck;  // DATA frames accepted since
static uint32_t s_repeatNext, s_repeatMs;
static uint8_t s_repeatCode;
static bool s_linkSeen;           // a LINK_OK this boot
static uint32_t s_linkOkMs, s_linkCheckMs;

// Times one OTA call into s_longestUs ("Longest pause" in STATUS).
struct PauseTimer {
    uint32_t t0 = micros();
    ~PauseTimer() {
        uint32_t d = micros() - t0;
        if (d > s_longestUs) s_longestUs = d;
    }
};

static uint16_t readBootloaderVersion() {
    const uint32_t* info = (const uint32_t*)BL_INFO_ADDR;
    return info[0] == BL_INFO_MAGIC ? (uint16_t)info[1] : 0;
}

void otaBegin() {
    s_blVersion = readBootloaderVersion();
    s_bus = ota_spi3_begin(kick);
    s_norId = ota_nor_init(s_bus);
    s_ok = ota_nor_capacity(s_norId) >= 0x200000UL;
    if (!s_ok) {
        msg.control.println(F("WARNING: firmware update unavailable: the SPI flash did not answer"));
        return;
    }
    ota_journal_load(&kFlash, &s_j);
    s_bootRec = s_j.cur;
    ota_recv_resume(&kFlash, &s_j, &s_rx);
    if (ota_app_recheck_backup(&kFlash, &s_j)) {
        msg.control.println(F("Firmware update: the running firmware changed since its backup; backing it up again"));
    }

    // What the bootloader did on the way here, said once and then cleared
    // from the journal (STATUS keeps showing it until the next reset).
    if (s_j.cur.state == OTA_ST_ROLLED_BACK) {
        msg.control.print(F("WARNING: firmware update rolled back ("));
        msg.control.print(ota_reason_name(s_j.cur.arg));
        msg.control.println(F("); the previous firmware and its config were restored"));
        ota_app_ack(&kFlash, &s_j);
    } else if (s_j.cur.state == OTA_ST_IDLE && s_j.cur.arg != OTA_R_NONE) {
        msg.control.print(F("WARNING: firmware update not installed ("));
        msg.control.print(ota_reason_name(s_j.cur.arg));
        msg.control.println(F(")"));
        ota_app_ack(&kFlash, &s_j);
    } else if (s_j.cur.state == OTA_ST_TESTING) {
        msg.control.print(F("New firmware: test boot "));
        msg.control.print(s_j.cur.n);
        msg.control.print(F(" of 3; it confirms itself after "));
        msg.control.print(CONFIRM_AFTER_MS / 1000);
        msg.control.println(F(" s up"));
    }
}

static void tellBle(uint8_t code);

static void backupService(uint32_t now) {
    if (s_j.cur.state != OTA_ST_STAGED) { s_backup.active = false; return; }
    // A new transfer is starting (the journal says STAGED until it records
    // RECEIVING): don't start or step a backup it's about to make moot.
    if (s_rx.active) return;
    if (!s_backup.active) {
        if (s_backupTries >= BACKUP_TRIES) return;
        if (!ota_backup_begin(&kFlash, &s_j, &s_backup)) { s_backupTries = BACKUP_TRIES; return; }
        ++s_backupTries;
    }
    if ((uint32_t)(now - s_backupLastMs) < BACKUP_STEP_MS) return;
    s_backupLastMs = now;
    int r = ota_backup_step(&kFlash, &s_j, &s_backup);
    if (r > 0) {
        msg.control.println(F("Firmware update: backup ready, SYSTEM UPDATE INSTALL CONFIRM installs"));
        tellBle(PREOBD_OTA_BACKUP_READY);
    } else if (r < 0 && s_backupTries >= BACKUP_TRIES) {
        msg.control.println(F("ERROR: firmware update: the backup copy failed; SYSTEM UPDATE STATUS"));
        tellBle(PREOBD_OTA_BACKUP_FAILED);
    }
}

// ---- the nRF link ----

static uint32_t nextOffset();

static uint8_t bleWindow() {
    return s_rx.active && s_rx.phase == OTA_RXP_DATA && s_src == SRC_BLE ? BLE_WINDOW : 0;
}

static uint8_t codeFor(ota_rx_result_t r) {
    switch (r) {
    case OTA_RX_OK:             return PREOBD_OTA_OK;
    case OTA_RX_DONE:           return PREOBD_OTA_STAGED;
    case OTA_RX_BAD_MANIFEST:   return PREOBD_OTA_BAD_MANIFEST;
    case OTA_RX_WRONG_BOARD:    return PREOBD_OTA_WRONG_BOARD;
    case OTA_RX_TOO_BIG:        return PREOBD_OTA_TOO_BIG;
    case OTA_RX_OLD_BOOTLOADER: return PREOBD_OTA_OLD_BOOTLOADER;
    case OTA_RX_BUSY:           return PREOBD_OTA_BUSY;
    case OTA_RX_NOT_STARTED:    return PREOBD_OTA_NOT_STARTED;
    case OTA_RX_BAD_OFFSET:     return PREOBD_OTA_OUT_OF_ORDER;
    case OTA_RX_FLASH:          return PREOBD_OTA_FLASH_ERROR;
    case OTA_RX_BAD_IMAGE:      return PREOBD_OTA_HASH_FAIL;
    case OTA_RX_WAIT:           return PREOBD_OTA_WAIT;
    }
    return PREOBD_OTA_BAD_REQUEST;
}

// What QUERY/END report when nothing more specific happened.
static uint8_t currentCode() {
    if (!s_ok) return PREOBD_OTA_NO_FLASH;
    if (s_rx.active) return s_rx.phase == OTA_RXP_DATA ? PREOBD_OTA_OK : PREOBD_OTA_WAIT;
    switch (s_j.cur.state) {
    case OTA_ST_STAGED:
        return s_backupTries >= BACKUP_TRIES && !s_backup.active ? PREOBD_OTA_BACKUP_FAILED : PREOBD_OTA_STAGED;
    case OTA_ST_BACKUP_READY:      return PREOBD_OTA_BACKUP_READY;
    case OTA_ST_INSTALL_REQUESTED:
    case OTA_ST_INSTALLING:
    case OTA_ST_ROLLBACK:          return PREOBD_OTA_BUSY;
    default: break;
    }
    if (s_lastRx != OTA_RX_OK && s_lastRx != OTA_RX_DONE && s_lastRx != OTA_RX_WAIT) return codeFor(s_lastRx);
    return PREOBD_OTA_OK;
}

static bool sendStatus(uint8_t op, uint8_t code) {
    if (!s_send) return false;
    const uint32_t next = s_rx.active ? nextOffset() : 0;
    const uint8_t win = bleWindow();
    const uint8_t st[PREOBD_OTA_STATUS_SIZE] = {
        PREOBD_OTA_MSG_STATUS, op, s_j.cur.state, code,
        (uint8_t)next, (uint8_t)(next >> 8), (uint8_t)(next >> 16), (uint8_t)(next >> 24), win,
    };
    if (!s_send(s_link, FRAME_TYPE_OTA_ACK, st, sizeof st)) {
        s_statusPending = true;   // the latest wins: it carries the newest next
        s_pendOp = op;
        s_pendCode = code;
        return false;
    }
    s_statusPending = false;
    s_lastWindow = win;
    s_ackedNext = next;
    s_framesSinceAck = 0;
    return true;
}

// OUT_OF_ORDER and WAIT once per gap, not once per frame in flight.
static void sendRepeatable(uint8_t op, uint8_t code) {
    const uint32_t now = millis();
    const uint32_t next = nextOffset();
    if (code == s_repeatCode && next == s_repeatNext && (uint32_t)(now - s_repeatMs) < BLE_REPEAT_MS) return;
    s_repeatCode = code;
    s_repeatNext = next;
    s_repeatMs = now;
    sendStatus(op, code);
}

// Unprompted news for a BLE client: only if BLE ran the last transfer.
static void tellBle(uint8_t code) {
    if (s_src == SRC_BLE) sendStatus(0, code);
}

static bool linkLive() {
    return s_linkSeen && (uint32_t)(millis() - s_linkOkMs) < LINK_FRESH_MS;
}

void otaSetFramedLink(void* link, OtaFrameSender send) {
    s_link = link;
    s_send = send;
}

static void linkService(uint32_t now) {
    if (!s_send) return;
    if (s_statusPending) sendStatus(s_pendOp, s_pendCode);
    // The window reopened (erase or check done): say so, the client waits.
    if (s_src == SRC_BLE && bleWindow() && !s_lastWindow) sendStatus(0, PREOBD_OTA_OK);
#ifndef OTA_TEST_NO_LINK_CHECK   // bench: an update that "breaks" the link must roll back
    if (s_linkCheckMs == 0 || (uint32_t)(now - s_linkCheckMs) >= LINK_CHECK_MS) {
        const uint8_t chk[1] = { PREOBD_OTA_MSG_LINK_CHECK };
        if (s_send(s_link, FRAME_TYPE_OTA_ACK, chk, sizeof chk)) s_linkCheckMs = now ? now : 1;
    }
#endif
}

// The other source's transfer, moving within the last 30 s. One resumed from
// the journal at boot belongs to nobody, so it holds nothing.
static bool heldByOther(uint8_t src) {
    return s_rx.active && s_src != src && s_src != SRC_NONE &&
           (uint32_t)(millis() - s_activityMs) < BUSY_HOLD_MS;
}

// Start, or resume, a transfer from either source.
static ota_rx_result_t beginFrom(uint8_t src, const uint8_t* man) {
    const uint32_t now = millis();
    ota_manifest_t m;
    if (heldByOther(src) &&
        (!ota_manifest_parse(man, &m) || memcmp(m.sha256, s_rx.man.sha256, 32) != 0)) {
        return OTA_RX_BUSY;   // another source's different image, still moving
    }
    ota_rx_result_t r = ota_recv_begin(&kFlash, &s_j, &s_rx, man, OTA_BOARD_ID, s_blVersion);
    if (r == OTA_RX_OK) {
        // Only now: a refused BEGIN must not cancel (and use up a try of)
        // the backup copy of an image already staged.
        s_backup.active = false;
        if (s_src != src) s_manHave = 0;   // USB's half-collected manifest, if any
        s_src = src;
        s_activityMs = now;
        s_backupTries = 0;
        s_lastRx = OTA_RX_OK;
    }
    return r;
}

static void rxService() {
    if (!s_rx.active) return;
    ota_rx_result_t r = ota_recv_poll(&kFlash, &s_j, &s_rx, OTA_BOARD_ID);
    if (r == OTA_RX_OK) return;
    s_lastRx = r;
    s_manHave = 0;
    tellBle(codeFor(r));
    if (r == OTA_RX_DONE) {
        s_backupTries = 0;
        msg.control.println(F("Firmware update: received and checked; backing up the running firmware"));
    } else {
        msg.control.print(F("ERROR: firmware update: transfer failed ("));
        msg.control.print(ota_rx_result_name(r));
        msg.control.println(F("); SYSTEM UPDATE STATUS"));
    }
}

void otaLoop() {
    if (!s_ok) return;
    PauseTimer pt;
    const uint32_t now = millis();
#ifndef OTA_TEST_NO_CONFIRM
    // D2: if the firmware that asked for this install had a live nRF link,
    // this one needs it too (an update that breaks the link rolls back).
    const bool linkOk = !(s_j.cur.arg & OTA_ARG_NEEDS_LINK) || s_linkSeen;
    if (s_j.cur.state == OTA_ST_TESTING && now >= CONFIRM_AFTER_MS && linkOk) {
        if (ota_app_confirm(&kFlash, &s_j)) {
            s_confirmed = true;
            msg.control.println(F("New firmware confirmed"));
        }
    }
#endif
    rxService();
    backupService(now);
    linkService(now);
}

// ---- status ----

static void printHash8(Print& out, const uint8_t* h) {
    for (int i = 0; i < 4; ++i) {
        if (h[i] < 0x10) out.print('0');
        out.print(h[i], HEX);
    }
}

static void printImage(Print& out, ota_mem_t mem, uint32_t base) {
    ota_image_info_t info;
    ota_img_result_t r = ota_image_parse(&kFlash, mem, base, &info);
    if (r == OTA_IMG_NO_MAGIC) { out.println(F("none")); return; }
    if (r != OTA_IMG_OK) { out.print(F("invalid (")); out.print((int)r); out.println(')'); return; }
    out.print(info.ver_major); out.print('.');
    out.print(info.ver_minor); out.print('.');
    out.print(info.ver_revision); out.print('+');
    out.print(info.ver_build);
    out.print(F(" @"));
    printHash8(out, info.git_hash);
    out.print(F(", "));
    out.print(info.total_size);
    out.print(F(" B, sha "));
    printHash8(out, info.sha256);
    out.println();
}

void otaPrintStatus(Print& out) {
    out.println(F("=== Firmware update ==="));
    out.print(F("Bootloader: "));
    if (s_blVersion) { out.print('v'); out.println(s_blVersion); }
    else out.println(F("unknown (none, or older than v1)"));
    if (!s_ok) {
        out.print(F("SPI flash: not found (JEDEC id "));
        out.print(s_norId, HEX);
        out.println(F("); updates unavailable"));
        return;
    }
    out.print(F("State: "));
    out.print(ota_state_name(s_j.cur.state));
    if (s_j.cur.state == OTA_ST_TESTING) {
        out.print(F(", test boot ")); out.print(s_j.cur.n); out.print(F(" of 3"));
        if ((s_j.cur.arg & OTA_ARG_NEEDS_LINK) && !s_linkSeen) out.print(F(", waiting for the Bluetooth link"));
    }
    out.print(F(" (journal seq "));
    out.print(s_j.cur.seq);
    out.println(')');
    out.print(F("At boot: "));
    out.print(ota_state_name(s_bootRec.state));
    if (s_bootRec.arg && (s_bootRec.state == OTA_ST_ROLLED_BACK || s_bootRec.state == OTA_ST_IDLE)) {
        out.print(F(" ("));
        out.print(ota_reason_name(s_bootRec.arg));
        out.print(')');
    }
    if (s_confirmed) out.print(F(", confirmed since"));
    out.println();
    out.print(F("Running: "));
    printImage(out, OTA_MEM_INT, OTA_APP_SLOT_ADDR);
    if (s_rx.active && s_rx.phase == OTA_RXP_MANIFEST) {
        out.println(F("Receiving: starting"));
    } else if (s_rx.active && s_rx.phase == OTA_RXP_ERASING) {
        out.print(F("Receiving: clearing the staging area, "));
        out.print(s_rx.erase_end ? (uint32_t)((uint64_t)s_rx.erase_at * 100 / s_rx.erase_end) : 0);
        out.println('%');
    } else if (s_rx.active && s_rx.phase == OTA_RXP_VERIFYING) {
        out.println(F("Receiving: all in, checking"));
    } else if (s_rx.active) {
        out.print(F("Receiving: "));
        out.print(s_rx.received);
        out.print('/');
        out.print(s_rx.man.length);
        out.print(F(" B (next offset "));
        out.print(OTA_MANIFEST_SIZE + s_rx.received);
        out.println(')');
    }
    const uint8_t st = s_j.cur.state;
    if (st == OTA_ST_STAGED || st == OTA_ST_BACKUP_READY || st == OTA_ST_INSTALL_REQUESTED) {
        out.print(F("Staged: "));
        printImage(out, OTA_MEM_NOR, OTA_NOR_STAGING);
    }
    if (st == OTA_ST_STAGED) {
        out.print(F("Backup: "));
        if (s_backup.active) {
            out.print(F("copying "));
            out.print(s_backup.total ? (uint32_t)((uint64_t)s_backup.off * 100 / s_backup.total) : 0);
            out.println('%');
        } else {
            out.println(s_backupTries >= BACKUP_TRIES ? F("FAILED") : F("waiting"));
        }
    } else if (st == OTA_ST_BACKUP_READY) {
        out.println(F("Backup: ready (SYSTEM UPDATE INSTALL CONFIRM installs)"));
    }
    if (s_send) {
        out.print(F("Bluetooth link: "));
        out.println(linkLive() ? F("answering") : (s_linkSeen ? F("silent") : F("no answer yet")));
    }
    if (s_rx.active) {
        out.print(F("Source: "));
        out.println(s_src == SRC_BLE ? F("Bluetooth") : F("USB"));
    }
    out.print(F("Longest pause: "));
    out.print(s_longestUs / 1000);
    out.print('.');
    out.print((s_longestUs / 100) % 10);
    out.println(F(" ms (the longest single update step since boot)"));
    if (s_lastRx != OTA_RX_OK && s_lastRx != OTA_RX_DONE && s_lastRx != OTA_RX_WAIT) {
        out.print(F("Last transfer error: "));
        out.println(ota_rx_result_name(s_lastRx));
    }
    // The bootloader raises BOR to level 3 once (OTA_PLAN.md §5.4).
    static const char* const kBor[4] = { "3 (2.7 V)", "2", "1", "off" };
    out.print(F("Brown-out reset: level "));
    out.println(kBor[(FLASH->OPTCR & FLASH_OPTCR_BOR_LEV) >> FLASH_OPTCR_BOR_LEV_Pos]);
    out.print(F("SPI flash: JEDEC "));
    out.print(s_norId, HEX);
    out.print(F(", "));
    out.print(ota_nor_capacity(s_norId) >> 20);
    out.println(F(" MB"));
}

// ---- transfer ----

static int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// Decodes into out (room for `cap`); -1 if malformed or too long.
static int b64decode(const char* s, uint8_t* out, int cap) {
    int n = 0, bits = 0;
    uint32_t acc = 0;
    for (; *s && *s != '='; ++s) {
        int v = b64val(*s);
        if (v < 0) return -1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    return n;
}

static uint32_t nextOffset() {
    return s_rx.active ? OTA_MANIFEST_SIZE + s_rx.received : s_manHave;
}

// UPDATE OK next=<n> | UPDATE WAIT next=<n> (erasing or checking: send
// <n> again shortly) | UPDATE ERROR <reason> next=<n>. The transfer's end
// shows in STATUS (and a console line) once the background check is done.
static bool reply(Print& out, ota_rx_result_t r) {
    if (r != OTA_RX_OK && r != OTA_RX_WAIT) s_lastRx = r;
    if (r == OTA_RX_OK) out.print(F("UPDATE OK next="));
    else if (r == OTA_RX_WAIT) out.print(F("UPDATE WAIT next="));
    else { out.print(F("UPDATE ERROR ")); out.print(ota_rx_result_name(r)); out.print(F(" next=")); }
    out.println(nextOffset());
    return r == OTA_RX_OK;
}

bool otaDataBase64(uint32_t offset, const char* b64, Print& out) {
    if (!s_ok) { out.println(F("UPDATE ERROR NO_FLASH next=0")); return false; }
    PauseTimer pt;
    uint8_t buf[96];
    int len = b64decode(b64, buf, sizeof buf);
    if (len <= 0) { out.println(F("UPDATE ERROR BAD_BASE64 next=0")); return false; }
    const uint8_t* p = buf;

    // The manifest: collected in RAM, then checked before anything is written.
    if (offset < OTA_MANIFEST_SIZE) {
        if (offset == 0) s_manHave = 0;
        if (offset != s_manHave) return reply(out, OTA_RX_BAD_OFFSET);
        uint32_t take = OTA_MANIFEST_SIZE - offset;
        if ((uint32_t)len < take) take = len;
        memcpy(s_man + offset, p, take);
        s_manHave += take;
        p += take;
        len -= take;
        offset += take;
        if (s_manHave < OTA_MANIFEST_SIZE) return reply(out, OTA_RX_OK);
        ota_rx_result_t r = beginFrom(SRC_USB, s_man);
        if (r != OTA_RX_OK) { s_manHave = 0; return reply(out, r); }
        if (len == 0 || offset != nextOffset()) return reply(out, OTA_RX_OK);   // resumed further on
    }
    if (!s_rx.active) return reply(out, OTA_RX_NOT_STARTED);
    // BLE's transfer is BUSY; one resumed after a reset waits for offset 0.
    if (s_src != SRC_USB) return reply(out, s_src == SRC_NONE ? OTA_RX_NOT_STARTED : OTA_RX_BUSY);
    ota_rx_result_t r = ota_recv_data(&kFlash, &s_j, &s_rx, offset - OTA_MANIFEST_SIZE, p,
                                      (uint32_t)len, OTA_BOARD_ID);
    if (r == OTA_RX_OK) s_activityMs = millis();
    return reply(out, r);
}

// ---- BLE: 0x20 frames through the nRF ----

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// A transfer BLE doesn't own: USB's (BUSY), or one resumed from the journal
// after a reset (NOT_STARTED: BEGIN again with the same manifest resumes it).
static uint8_t otherSourceCode() {
    return s_src == SRC_NONE ? PREOBD_OTA_NOT_STARTED : PREOBD_OTA_BUSY;
}

static void bleData(const uint8_t* p, uint16_t n) {
    if (n < 5) { sendStatus(PREOBD_OTA_OP_DATA, PREOBD_OTA_BAD_REQUEST); return; }
    if (!s_rx.active) { sendRepeatable(PREOBD_OTA_OP_DATA, PREOBD_OTA_NOT_STARTED); return; }
    // Resumed from the journal after a reset: nobody owns it until a BEGIN.
    if (s_src != SRC_BLE) { sendRepeatable(PREOBD_OTA_OP_DATA, otherSourceCode()); return; }
    const uint32_t off = le32(p + 1);
    if (s_rx.phase != OTA_RXP_DATA) { sendRepeatable(PREOBD_OTA_OP_DATA, PREOBD_OTA_WAIT); return; }
    if (off != nextOffset()) { sendRepeatable(PREOBD_OTA_OP_DATA, PREOBD_OTA_OUT_OF_ORDER); return; }
    ota_rx_result_t r = ota_recv_data(&kFlash, &s_j, &s_rx, off - OTA_MANIFEST_SIZE, p + 5,
                                      (uint32_t)(n - 5), OTA_BOARD_ID);
    if (r == OTA_RX_OK) {
        s_activityMs = millis();
        // Acknowledge every BLE_ACK_BYTES, and the last byte (the window
        // closes then: the check runs).
        // Also every half window of frames: at a small MTU 8 frames are
        // under BLE_ACK_BYTES, and the sender would wait for its timeout.
        if (++s_framesSinceAck >= BLE_WINDOW / 2 || nextOffset() - s_ackedNext >= BLE_ACK_BYTES ||
            s_rx.phase != OTA_RXP_DATA)
            sendStatus(PREOBD_OTA_OP_DATA, PREOBD_OTA_OK);
        return;
    }
    if (r == OTA_RX_WAIT || r == OTA_RX_BAD_OFFSET) { sendRepeatable(PREOBD_OTA_OP_DATA, codeFor(r)); return; }
    s_lastRx = r;
    sendStatus(PREOBD_OTA_OP_DATA, codeFor(r));
}

void otaHandleFrame(const uint8_t* p, uint16_t n) {
    if (n < 1) return;
    PauseTimer pt;
    const uint8_t op = p[0];
    if (op == PREOBD_OTA_OP_LINK_OK) {
        s_linkSeen = true;
        s_linkOkMs = millis();
        return;
    }
    if (!s_ok) { sendStatus(op, PREOBD_OTA_NO_FLASH); return; }
    switch (op) {
    case PREOBD_OTA_OP_BEGIN: {
        if (n != 1 + OTA_MANIFEST_SIZE) { sendStatus(op, PREOBD_OTA_BAD_REQUEST); return; }
        ota_rx_result_t r = beginFrom(SRC_BLE, p + 1);
        if (r != OTA_RX_OK) { if (r != OTA_RX_BUSY) s_lastRx = r; sendStatus(op, codeFor(r)); return; }
        s_repeatMs = millis() - BLE_REPEAT_MS;   // a fresh start: repeats may go at once
        sendStatus(op, s_rx.received ? PREOBD_OTA_RESUME : PREOBD_OTA_OK);
        return;
    }
    case PREOBD_OTA_OP_DATA:
        bleData(p, n);
        return;
    case PREOBD_OTA_OP_END:
    case PREOBD_OTA_OP_QUERY:
        sendStatus(op, s_rx.active && s_src != SRC_BLE ? otherSourceCode() : currentCode());
        return;
    case PREOBD_OTA_OP_ABORT:
        if (heldByOther(SRC_BLE)) {
            sendStatus(op, PREOBD_OTA_BUSY);   // USB's transfer, still moving
            return;
        }
        s_backup.active = false;
        s_manHave = 0;
        sendStatus(op, ota_recv_abort(&kFlash, &s_j, &s_rx) ? PREOBD_OTA_OK : PREOBD_OTA_BUSY);
        return;
    default:
        sendStatus(op, PREOBD_OTA_BAD_REQUEST);
        return;
    }
}

bool otaAbort(Print& out) {
    if (!s_ok) { out.println(F("ERROR: no SPI flash")); return false; }
    s_backup.active = false;
    s_manHave = 0;
    if (!ota_recv_abort(&kFlash, &s_j, &s_rx)) {
        out.println(F("ERROR: an install is under way; nothing to abort"));
        return false;
    }
    out.println(F("Firmware update dropped"));
    return true;
}

bool otaRequestInstall(Print& out) {
    if (!s_ok) { out.println(F("ERROR: no SPI flash")); return false; }
    if (s_rx.active) {
        out.println(F("ERROR: a transfer is under way (SYSTEM UPDATE STATUS, or SYSTEM UPDATE ABORT)"));
        return false;
    }
    if (s_j.cur.state == OTA_ST_STAGED) {
        out.println(F("ERROR: the backup of the running firmware isn't ready yet (SYSTEM UPDATE STATUS)"));
        return false;
    }
    if (s_j.cur.state != OTA_ST_BACKUP_READY) {
        out.println(F("ERROR: no firmware staged (SYSTEM UPDATE STATUS)"));
        return false;
    }
    WatchdogScope wd(8000, "OTA");
    // D2: with a live nRF link now, the new firmware must bring it up too.
    const bool needLink = linkLive();
    if (!ota_app_request_install(&kFlash, &s_j, needLink ? OTA_ARG_NEEDS_LINK : 0)) {
        out.println(F("ERROR: couldn't back up the config, or the running firmware isn't the one backed up"));
        return false;
    }
    out.println(F("Installing: restarting into the bootloader. Outputs and relays are off until"));
    out.println(F("the new firmware runs (typically 10-20 s, up to about 35 s)."));
    if (needLink) out.println(F("It confirms itself once it reaches the Bluetooth module, or rolls back."));
    return true;
}

#endif // INCLUDE_OTA
