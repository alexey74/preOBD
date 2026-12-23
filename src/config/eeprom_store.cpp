/*
 * eeprom_store.cpp - see eeprom_store.h
 */

#include "eeprom_store.h"
#include "system_config.h"      // EEPROM_WDT_WINDOW_MS
#include "../core/watchdog.h"
#include "../core/message_api.h"

#ifndef FLASHMEM
#define FLASHMEM
#endif

#if defined(ARDUINO_ARCH_STM32)

#include <Arduino.h>
#include "flash_slots.h"
#include "ota_hash.h"           // lib/ota_common: ota_crc32 (two-copy store)

// The flash the store lives in, named by board.h: sectors the linker never
// places code in. Either two sectors written alternately (EEPROM_FLASH_*_A/B,
// flash_slots.h: the OTA layout, OTA_PLAN.md §3.1) or one sector rewritten
// in place (EEPROM_FLASH_SECTOR/ADDR). The two formats differ, so a board
// moved from one to the other starts from defaults.
#if defined(EEPROM_FLASH_SECTOR_A) && defined(EEPROM_FLASH_ADDR_A) && \
    defined(EEPROM_FLASH_SECTOR_B) && defined(EEPROM_FLASH_ADDR_B)
#  define EEPROM_TWO_COPIES 1
#elif defined(EEPROM_FLASH_SECTOR) && defined(EEPROM_FLASH_ADDR)
#  define EEPROM_TWO_COPIES 0
#else
#  error "eeprom_store.cpp: STM32 boards define EEPROM_FLASH_SECTOR_A/B + EEPROM_FLASH_ADDR_A/B, or EEPROM_FLASH_SECTOR + EEPROM_FLASH_ADDR, in board.h"
#endif
static_assert(EEPROM_TOTAL_BYTES % 4 == 0, "the store is programmed in words");

FlashEeprom EEPROM;

static bool programWords(uint32_t addr, const uint8_t* src, uint32_t len) {
    for (uint32_t off = 0; off < len; off += 4) {
        uint32_t word;
        memcpy(&word, src + off, 4);
        if (word == 0xFFFFFFFFUL) continue;   // erased flash already reads so
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + off, word) != HAL_OK) return false;
    }
    return true;
}

static bool eraseSector(uint32_t sector) {
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
    FLASH_EraseInitTypeDef erase = {};
    erase.TypeErase = FLASH_TYPEERASE_SECTORS;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;   // 2.7-3.6 V: 32-bit program
    erase.Sector = sector;
    erase.NbSectors = 1;
    uint32_t badSector = 0;
    return HAL_FLASHEx_Erase(&erase, &badSector) == HAL_OK;
}

#if EEPROM_TWO_COPIES


static const uint32_t kSlotAddr[2] = { EEPROM_FLASH_ADDR_A, EEPROM_FLASH_ADDR_B };
static const uint32_t kSlotSector[2] = { EEPROM_FLASH_SECTOR_A, EEPROM_FLASH_SECTOR_B };

static const ConfigSlotTrailer& trailerAt(int slot) {
    return *(const ConfigSlotTrailer*)(kSlotAddr[slot] + EEPROM_TOTAL_BYTES);
}

static bool slotValid(int slot) {
    return configSlotValid(trailerAt(slot),
                           ota_crc32((const void*)kSlotAddr[slot], EEPROM_TOTAL_BYTES));
}

void FlashEeprom::load() {
    if (loaded_) return;
    bool a = slotValid(0), b = slotValid(1);
    slot_ = configSlotPick(a, trailerAt(0).seq, b, trailerAt(1).seq);
    if (slot_ >= 0) {
        memcpy(image_, (const void*)kSlotAddr[slot_], EEPROM_TOTAL_BYTES);
        seq_ = trailerAt(slot_).seq;
    } else {
        // Never saved: the store reads as erased EEPROM, and its loader sees
        // no valid config and starts from defaults.
        memset(image_, 0xFF, EEPROM_TOTAL_BYTES);
        seq_ = 0;
    }
    loaded_ = true;
}

FLASHMEM bool FlashEeprom::commit() {
    if (!dirty_) return true;

    // A 16 KB sector erase stalls every flash fetch, ISRs included, for a few
    // hundred ms, while the watchdog's own clock keeps counting.
    WatchdogScope wd(EEPROM_WDT_WINDOW_MS, "FLASH");

    // Write the copy we didn't load from; the current one stays intact until
    // the new trailer, programmed last, makes the new copy current.
    const int target = slot_ == 0 ? 1 : 0;
    ConfigSlotTrailer t;
    t.magic = CONFIG_SLOT_MAGIC;
    t.seq = seq_ + 1;
    t.crc = ota_crc32(image_, EEPROM_TOTAL_BYTES);
    t.seqInv = ~t.seq;

    bool ok = false;
    HAL_FLASH_Unlock();
    if (eraseSector(kSlotSector[target])) {
        ok = programWords(kSlotAddr[target], image_, EEPROM_TOTAL_BYTES) &&
             memcmp((const void*)kSlotAddr[target], image_, EEPROM_TOTAL_BYTES) == 0 &&
             programWords(kSlotAddr[target] + EEPROM_TOTAL_BYTES, (const uint8_t*)&t, sizeof t);
    }
    HAL_FLASH_Lock();

    ok = ok && slotValid(target) && trailerAt(target).seq == t.seq;
    if (ok) {                 // a failed write stays dirty: the next save retries
        slot_ = target;
        seq_ = t.seq;
        dirty_ = false;
    }
    return ok;
}

#else // one sector, rewritten in place

void FlashEeprom::load() {
    if (loaded_) return;
    memcpy(image_, (const void*)EEPROM_FLASH_ADDR, EEPROM_TOTAL_BYTES);
    loaded_ = true;
}

FLASHMEM bool FlashEeprom::commit() {
    if (!dirty_) return true;

    // An erase stalls every flash fetch, ISRs included, for ~1-2 s on a
    // 128 KB sector, while the watchdog's own clock keeps counting.
    WatchdogScope wd(EEPROM_WDT_WINDOW_MS, "FLASH");

    HAL_FLASH_Unlock();
    bool ok = eraseSector(EEPROM_FLASH_SECTOR) &&
              programWords(EEPROM_FLASH_ADDR, image_, EEPROM_TOTAL_BYTES);
    HAL_FLASH_Lock();

    ok = ok && memcmp((const void*)EEPROM_FLASH_ADDR, image_, EEPROM_TOTAL_BYTES) == 0;
    if (ok) dirty_ = false;   // a failed write stays dirty: the next save retries
    return ok;
}

#endif // EEPROM_TWO_COPIES

#endif // ARDUINO_ARCH_STM32

#if defined(ESP32)

FLASHMEM bool eepromStoreBegin() {
    if (EEPROM.begin(EEPROM_TOTAL_BYTES)) return true;
    msg.control.println(F("ERROR: EEPROM store failed to start, configuration will not load or save"));
    return false;
}

#endif // ESP32

#if EEPROM_STORE_COMMITS

static uint8_t s_batchDepth = 0;
static bool s_commitFailed = false;

EepromBatch::EepromBatch() {
    if (s_batchDepth++ == 0) s_commitFailed = false;
}

EepromBatch::~EepromBatch() {
    if (--s_batchDepth != 0) return;
#if defined(ESP32)
    // ESP32's commit() writes the buffer to flash: not instant, and it
    // stalls the core's flash cache like the STM32 erase above.
    WatchdogScope wd(EEPROM_WDT_WINDOW_MS, "FLASH");
#endif
    if (!EEPROM.commit()) {
        s_commitFailed = true;
        msg.control.println(F("ERROR: flash write failed, configuration NOT saved"));
    }
}

bool eepromCommitFailed() { return s_commitFailed; }

#endif // EEPROM_STORE_COMMITS
