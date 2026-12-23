/*
 * ota_update.cpp - see ota_update.h.
 */
#include "ota_update.h"

#if INCLUDE_OTA

#include <string.h>

#include "../core/message_api.h"
#include "../core/watchdog.h"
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

// Backup pre-copy: one 4 KB piece per loop pass at most this often, so a
// running engine's loop isn't starved (each piece is a NOR erase + 16 pages).
static const uint32_t BACKUP_STEP_MS = 20;
static const uint8_t  BACKUP_TRIES = 3;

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
static bool norErase(void*, uint32_t addr, uint32_t size) { return ota_nor_erase(s_bus, addr, size); }
static bool norProgram(void*, uint32_t addr, const uint8_t* src, uint32_t len) {
    return ota_nor_program(s_bus, addr, src, len);
}
static void norRead(void*, uint32_t addr, uint8_t* dst, uint32_t len) { ota_nor_read(s_bus, addr, dst, len); }
static void kick(void*) { watchdogReset(); }

static const ota_flash_t kFlash = {
    nullptr, intErase, intProgram, intRead, norErase, norProgram, norRead, kick,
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

static void backupService(uint32_t now) {
    if (s_j.cur.state != OTA_ST_STAGED) { s_backup.active = false; return; }
    if (!s_backup.active) {
        if (s_backupTries >= BACKUP_TRIES) return;
        if (!ota_backup_begin(&kFlash, &s_j, &s_backup)) { s_backupTries = BACKUP_TRIES; return; }
        ++s_backupTries;
    }
    if ((uint32_t)(now - s_backupLastMs) < BACKUP_STEP_MS) return;
    s_backupLastMs = now;
    int r = ota_backup_step(&kFlash, &s_j, &s_backup);
    if (r > 0) msg.control.println(F("Firmware update: backup ready, SYSTEM UPDATE INSTALL CONFIRM installs"));
    else if (r < 0 && s_backupTries >= BACKUP_TRIES)
        msg.control.println(F("ERROR: firmware update: the backup copy failed; SYSTEM UPDATE STATUS"));
}

void otaLoop() {
    if (!s_ok) return;
    const uint32_t now = millis();
#ifndef OTA_TEST_NO_CONFIRM
    if (s_j.cur.state == OTA_ST_TESTING && now >= CONFIRM_AFTER_MS) {
        if (ota_app_confirm(&kFlash, &s_j)) {
            s_confirmed = true;
            msg.control.println(F("New firmware confirmed"));
        }
    }
#endif
    backupService(now);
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
    if (s_j.cur.state == OTA_ST_TESTING) { out.print(F(", test boot ")); out.print(s_j.cur.n); out.print(F(" of 3")); }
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
    if (s_rx.active) {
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
    if (s_lastRx != OTA_RX_OK && s_lastRx != OTA_RX_DONE) {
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

static bool reply(Print& out, ota_rx_result_t r) {
    if (r != OTA_RX_OK) s_lastRx = r;
    if (r == OTA_RX_DONE) {
        out.println(F("UPDATE DONE"));
        return true;
    }
    if (r == OTA_RX_OK) out.print(F("UPDATE OK next="));
    else { out.print(F("UPDATE ERROR ")); out.print(ota_rx_result_name(r)); out.print(F(" next=")); }
    out.println(nextOffset());
    return r == OTA_RX_OK;
}

bool otaDataBase64(uint32_t offset, const char* b64, Print& out) {
    if (!s_ok) { out.println(F("UPDATE ERROR NO_FLASH next=0")); return false; }
    uint8_t buf[96];
    int len = b64decode(b64, buf, sizeof buf);
    if (len <= 0) { out.println(F("UPDATE ERROR BAD_BASE64 next=0")); return false; }
    const uint8_t* p = buf;

    // The manifest: collected in RAM, then checked before anything is written.
    if (offset < OTA_MANIFEST_SIZE) {
        if (offset == 0) { s_manHave = 0; s_rx.active = false; }
        if (offset != s_manHave) return reply(out, OTA_RX_BAD_OFFSET);
        uint32_t take = OTA_MANIFEST_SIZE - offset;
        if ((uint32_t)len < take) take = len;
        memcpy(s_man + offset, p, take);
        s_manHave += take;
        p += take;
        len -= take;
        offset += take;
        if (s_manHave < OTA_MANIFEST_SIZE) return reply(out, OTA_RX_OK);
        s_backup.active = false;
        WatchdogScope wd(8000, "OTA");
        ota_rx_result_t r = ota_recv_begin(&kFlash, &s_j, &s_rx, s_man, OTA_BOARD_ID, s_blVersion);
        if (r != OTA_RX_OK) { s_manHave = 0; return reply(out, r); }
        s_backupTries = 0;
        if (len == 0 || offset != nextOffset()) return reply(out, OTA_RX_OK);   // resumed further on
    }
    if (!s_rx.active) return reply(out, OTA_RX_NOT_STARTED);
    WatchdogScope wd(8000, "OTA");
    ota_rx_result_t r = ota_recv_data(&kFlash, &s_j, &s_rx, offset - OTA_MANIFEST_SIZE, p,
                                      (uint32_t)len, OTA_BOARD_ID);
    if (r == OTA_RX_DONE) s_manHave = 0;
    return reply(out, r);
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
    if (s_j.cur.state == OTA_ST_STAGED) {
        out.println(F("ERROR: the backup of the running firmware isn't ready yet (SYSTEM UPDATE STATUS)"));
        return false;
    }
    if (s_j.cur.state != OTA_ST_BACKUP_READY) {
        out.println(F("ERROR: no firmware staged (SYSTEM UPDATE STATUS)"));
        return false;
    }
    WatchdogScope wd(8000, "OTA");
    if (!ota_app_request_install(&kFlash, &s_j)) {
        out.println(F("ERROR: couldn't back up the config, or the running firmware isn't the one backed up"));
        return false;
    }
    out.println(F("Installing: restarting into the bootloader. Outputs and relays are off until"));
    out.println(F("the new firmware runs (typically 10-20 s, up to about 35 s)."));
    return true;
}

#endif // INCLUDE_OTA
