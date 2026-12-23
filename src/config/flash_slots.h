/*
 * flash_slots.h - which of two flash copies of the config store is current.
 *
 * STM32 keeps the store in two flash sectors and writes each save to the one
 * it didn't load from (OTA_PLAN.md §6, D1). A copy is image + trailer, the
 * trailer programmed last: a power cut mid-save leaves no valid trailer on the
 * new copy, so the old one still loads. Plain C++, no Arduino, so the choice
 * is tested natively (test_config_slots).
 */
#ifndef FLASH_SLOTS_H
#define FLASH_SLOTS_H

#include <stdint.h>

struct ConfigSlotTrailer {
    uint32_t magic;      // CONFIG_SLOT_MAGIC
    uint32_t seq;        // save count; the higher valid one is current
    uint32_t crc;        // CRC-32 (zlib) of the image
    uint32_t seqInv;     // ~seq: a torn trailer can't pass for a real one
};

static const uint32_t CONFIG_SLOT_MAGIC = 0x47464350UL;   // "PCFG"

inline bool configSlotValid(const ConfigSlotTrailer& t, uint32_t imageCrc) {
    return t.magic == CONFIG_SLOT_MAGIC && t.seqInv == ~t.seq && t.crc == imageCrc;
}

// 0 or 1 for the current copy, -1 if neither is valid. Sequence numbers
// compare by signed difference, so the order survives a wrap.
inline int configSlotPick(bool validA, uint32_t seqA, bool validB, uint32_t seqB) {
    if (validA && validB) return (int32_t)(seqB - seqA) > 0 ? 1 : 0;
    if (validA) return 0;
    if (validB) return 1;
    return -1;
}

#endif // FLASH_SLOTS_H
