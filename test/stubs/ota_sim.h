// ota_sim.h — simulated STM32F405 internal flash + 2 MB SPI NOR for the OTA
// tests (lib/ota_common), with power cuts.
//
// Every erase and program counts as one operation. Set g_sim.cut_at to N and
// the Nth operation is torn the way a power cut tears it (an erase leaves a
// prefix erased and the rest scrambled; a program lands only a random prefix),
// then control longjmp()s back to the test, as if the board lost power. Reads
// never fail. Programming ANDs into what is there, like both real parts.
#ifndef OTA_SIM_H
#define OTA_SIM_H

#include <setjmp.h>
#include <stdint.h>
#include <string.h>

#include "ota_flash.h"
#include "ota_layout.h"

struct OtaSim {
    uint8_t  intf[OTA_INT_FLASH_SIZE];
    uint8_t  nor[0x200000];
    long     ops;
    long     cut_at;      // -1: never
    uint32_t rng;
    jmp_buf* cut_jmp;     // where a cut returns to
    bool     int_fails;   // internal erase/program refuse (a worn or protected sector)
    int      busy_left;   // polls a background NOR erase still reports busy
    int      busy_violations;   // NOR accesses made while an erase was running
};

static OtaSim g_sim;

static uint32_t sim_rand() {
    g_sim.rng = g_sim.rng * 1103515245u + 12345u;
    return g_sim.rng >> 8;
}

// True if this operation is the one that loses power.
static bool sim_tick() {
    ++g_sim.ops;
    return g_sim.cut_at >= 0 && g_sim.ops == g_sim.cut_at;
}

[[noreturn]] static void sim_power_cut() {
    g_sim.cut_at = -1;
    g_sim.busy_left = 0;   // power-up: no erase running
    longjmp(*g_sim.cut_jmp, 1);
}

// The bootloader's sectors (0-1) are never written by the shared code: the
// bootloader's own driver refuses it too, but the logic must not ask.
static int g_sim_bootloader_writes;
static void sim_bootloader_touched() { ++g_sim_bootloader_writes; }

static void sim_tear_erase(uint8_t* p, uint32_t n) {
    uint32_t done = sim_rand() % (n + 1);
    memset(p, 0xFF, done);
    for (uint32_t i = done; i < n; ++i) p[i] &= (uint8_t)sim_rand();   // half-erased garbage
    sim_power_cut();
}

static void sim_program(uint8_t* dst, const uint8_t* src, uint32_t len) {
    if (sim_tick()) {
        uint32_t done = sim_rand() % (len + 1);
        for (uint32_t i = 0; i < done; ++i) dst[i] &= src[i];
        sim_power_cut();
    }
    for (uint32_t i = 0; i < len; ++i) dst[i] &= src[i];
}

static bool sim_int_erase(void*, int sector) {
    if (sector < OTA_CFG_FIRST_SECTOR) sim_bootloader_touched();
    if (g_sim.int_fails) return false;
    uint8_t* p = g_sim.intf + (ota_int_sector_addr(sector) - OTA_INT_FLASH_BASE);
    uint32_t n = ota_int_sector_size(sector);
    if (sim_tick()) sim_tear_erase(p, n);
    memset(p, 0xFF, n);
    return true;
}
static bool sim_int_program(void*, uint32_t addr, const uint8_t* src, uint32_t len) {
    if (addr < ota_int_sector_addr(OTA_CFG_FIRST_SECTOR)) sim_bootloader_touched();
    if (g_sim.int_fails) return false;
    sim_program(g_sim.intf + (addr - OTA_INT_FLASH_BASE), src, len);
    return true;
}
static void sim_int_read(void*, uint32_t addr, uint8_t* dst, uint32_t len) {
    memcpy(dst, g_sim.intf + (addr - OTA_INT_FLASH_BASE), len);
}
static void sim_nor_access() {
    if (g_sim.busy_left > 0) ++g_sim.busy_violations;
}
static bool sim_nor_erase(void*, uint32_t addr, uint32_t size) {
    sim_nor_access();
    // One operation per 4 KB sector, like the real part.
    for (uint32_t o = 0; o < size; o += OTA_NOR_SECTOR) {
        if (sim_tick()) sim_tear_erase(g_sim.nor + addr + o, OTA_NOR_SECTOR);
        memset(g_sim.nor + addr + o, 0xFF, OTA_NOR_SECTOR);
    }
    return true;
}
static bool sim_nor_program(void*, uint32_t addr, const uint8_t* src, uint32_t len) {
    sim_nor_access();
    sim_program(g_sim.nor + addr, src, len);
    return true;
}
static void sim_nor_read(void*, uint32_t addr, uint8_t* dst, uint32_t len) {
    sim_nor_access();
    memcpy(dst, g_sim.nor + addr, len);
}

// A background erase: the bits change at once (a cut still tears them), and
// the part then reports busy for two polls, like the real chip for ~45 ms.
static bool sim_nor_erase_start(void* ctx, uint32_t addr, uint32_t size) {
    bool ok = sim_nor_erase(ctx, addr, size);
    g_sim.busy_left = 2;
    return ok;
}
static bool sim_nor_busy(void*) {
    if (g_sim.busy_left > 0) { --g_sim.busy_left; return true; }
    return false;
}

static const ota_flash_t kSimFlash = {
    nullptr, sim_int_erase, sim_int_program, sim_int_read,
    sim_nor_erase, sim_nor_program, sim_nor_read, nullptr,
    sim_nor_erase_start, sim_nor_busy,
};

static void sim_reset() {
    memset(g_sim.intf, 0xFF, sizeof g_sim.intf);
    memset(g_sim.nor, 0xFF, sizeof g_sim.nor);
    g_sim.ops = 0;
    g_sim.cut_at = -1;
    g_sim.rng = 1;
    g_sim.int_fails = false;
    g_sim.busy_left = 0;
    g_sim.busy_violations = 0;
}

#endif  // OTA_SIM_H
