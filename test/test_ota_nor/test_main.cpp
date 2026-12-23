// test_ota_nor — lib/ota_common's SPI NOR commands against a fake 25-series
// chip that behaves like the datasheet: commands only act on CS rising, a
// write needs WEL, page program wraps inside its 256-byte page, programming
// only clears bits, and the chip ignores everything but RDSR while busy.

#include <string.h>
#include <unity.h>

#include "ota_nor.h"

namespace {

struct FakeNor {
    uint8_t  mem[0x200000];
    bool     sel = false;
    uint8_t  cmd = 0;
    uint32_t idx = 0, addr = 0;
    uint8_t  page[256];
    uint32_t pageLen = 0;
    bool     wel = false;
    int      busyPolls = 0;       // RDSR reads left reporting WIP
    bool     asleep = true;
    int      violations = 0;      // commands sent while busy or asleep
    int      erases4k = 0, erases64k = 0, programs = 0, kicks = 0;
    bool     stuck = false;       // the next erase never finishes
};

FakeNor g;

void sel(void*, bool on) {
    if (on) { g.sel = true; g.idx = 0; g.pageLen = 0; return; }
    g.sel = false;
    if (g.idx == 0) return;
    // Commands that act on CS rising.
    bool busy = g.busyPolls > 0;
    switch (g.cmd) {
    case 0xAB: g.asleep = false; break;
    case 0x06: if (!busy) g.wel = true; break;
    case 0x02:
        if (busy || !g.wel || g.idx < 4) { if (busy) ++g.violations; break; }
        for (uint32_t i = 0; i < g.pageLen; ++i) {
            uint32_t a = (g.addr & ~0xFFu) | ((g.addr + i) & 0xFFu);   // wraps in the page
            g.mem[a] &= g.page[i];
        }
        ++g.programs; g.wel = false; g.busyPolls = 2;
        break;
    case 0x20: case 0xD8: {
        if (busy || !g.wel || g.idx != 4) { if (busy) ++g.violations; break; }
        uint32_t n = g.cmd == 0x20 ? 0x1000 : 0x10000;
        memset(g.mem + (g.addr & ~(n - 1)), 0xFF, n);
        (g.cmd == 0x20 ? g.erases4k : g.erases64k)++;
        g.wel = false; g.busyPolls = g.stuck ? 0x7FFFFFFF : g.cmd == 0x20 ? 5 : 50;
        break;
    }
    default: break;
    }
}

uint8_t byte(uint8_t tx) {
    uint8_t rx = 0xFF;
    uint32_t i = g.idx++;
    if (i == 0) {
        g.cmd = tx;
        if (g.asleep && tx != 0xAB) ++g.violations;
        if (g.busyPolls > 0 && tx != 0x05) ++g.violations;
        return rx;
    }
    switch (g.cmd) {
    case 0x05:
        rx = (g.busyPolls > 0 ? 1 : 0) | (g.wel ? 2 : 0);
        if (g.busyPolls > 0) --g.busyPolls;
        break;
    case 0x9F: { static const uint8_t id[3] = { 0xC8, 0x40, 0x15 }; if (i <= 3) rx = id[i - 1]; break; }
    case 0x03: case 0x02: case 0x20: case 0xD8:
        if (i <= 3) { g.addr = (g.addr << 8) | tx; if (i == 1) g.addr = tx; break; }
        if (g.cmd == 0x03) rx = g.mem[(g.addr + (i - 4)) % sizeof g.mem];
        if (g.cmd == 0x02 && g.pageLen < 256) g.page[g.pageLen++] = tx;
        break;
    default: break;
    }
    return rx;
}

void xfer(void*, const uint8_t* tx, uint8_t* rx, uint32_t len) {
    TEST_ASSERT_TRUE_MESSAGE(g.sel, "transfer with CS high");
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t r = byte(tx ? tx[i] : 0xFF);
        if (rx) rx[i] = r;
    }
}

void kick(void*) { ++g.kicks; }

const ota_nor_bus_t kBus = { nullptr, sel, xfer, kick };

void fresh() {
    g = FakeNor();
    memset(g.mem, 0xA5, sizeof g.mem);   // not erased: erase must happen
}

}  // namespace

void setUp() { fresh(); }
void tearDown() {}

void test_init_wakes_and_reads_id() {
    uint32_t id = ota_nor_init(&kBus);
    TEST_ASSERT_EQUAL_HEX32(0xC84015, id);
    TEST_ASSERT_EQUAL_UINT32(0x200000, ota_nor_capacity(id));
    TEST_ASSERT_EQUAL_INT(0, g.violations);
    TEST_ASSERT_EQUAL_UINT32(0, ota_nor_capacity(0xFFFFFF));
    TEST_ASSERT_EQUAL_UINT32(0, ota_nor_capacity(0));
}

void test_erase_uses_blocks_where_aligned() {
    ota_nor_init(&kBus);
    // 4 KB below a 64 KB boundary, one whole block, 8 KB past it.
    TEST_ASSERT_TRUE(ota_nor_erase(&kBus, 0x00F000, 0x1000 + 0x10000 + 0x2000));
    TEST_ASSERT_EQUAL_INT(3, g.erases4k);
    TEST_ASSERT_EQUAL_INT(1, g.erases64k);
    for (uint32_t a = 0x00F000; a < 0x022000; ++a) TEST_ASSERT_EQUAL_HEX8(0xFF, g.mem[a]);
    TEST_ASSERT_EQUAL_HEX8(0xA5, g.mem[0x00EFFF]);
    TEST_ASSERT_EQUAL_HEX8(0xA5, g.mem[0x022000]);
    TEST_ASSERT_EQUAL_INT(0, g.violations);
    TEST_ASSERT_FALSE(ota_nor_erase(&kBus, 0x000800, 0x1000));   // unaligned refused
}

void test_program_splits_at_pages_and_reads_back() {
    static uint8_t src[1000], back[1000];
    for (unsigned i = 0; i < sizeof src; ++i) src[i] = (uint8_t)(i * 7 + 3);
    ota_nor_init(&kBus);
    TEST_ASSERT_TRUE(ota_nor_erase(&kBus, 0x10000, 0x1000));
    // Starts 0x30 short of a page end: 5 page programs, none may wrap.
    TEST_ASSERT_TRUE(ota_nor_program(&kBus, 0x100D0, src, sizeof src));
    TEST_ASSERT_EQUAL_INT(5, g.programs);
    ota_nor_read(&kBus, 0x100D0, back, sizeof back);
    TEST_ASSERT_EQUAL_MEMORY(src, back, sizeof src);
    TEST_ASSERT_EQUAL_HEX8(0xFF, g.mem[0x100CF]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, g.mem[0x100D0 + sizeof src]);
    TEST_ASSERT_EQUAL_INT(0, g.violations);
}

void test_non_blocking_erase() {
    ota_nor_init(&kBus);
    TEST_ASSERT_TRUE(ota_nor_erase_start(&kBus, 0x20000, 0x10000));
    int polls = 0;
    while (ota_nor_busy(&kBus)) ++polls;
    TEST_ASSERT_TRUE(polls > 0);
    TEST_ASSERT_EQUAL_INT(1, g.erases64k);
    TEST_ASSERT_FALSE(ota_nor_erase_start(&kBus, 0x21000, 0x10000));   // block must be aligned
    TEST_ASSERT_FALSE(ota_nor_erase_start(&kBus, 0x21000, 0x2000));    // only 4 KB or 64 KB
    TEST_ASSERT_EQUAL_INT(0, g.violations);
}

void test_stuck_busy_times_out_and_kicks() {
    ota_nor_init(&kBus);
    g.stuck = true;
    TEST_ASSERT_FALSE(ota_nor_erase(&kBus, 0x1000, 0x1000));
    TEST_ASSERT_TRUE(g.kicks > 1000);
    TEST_ASSERT_EQUAL_INT(0, g.violations);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_init_wakes_and_reads_id);
    RUN_TEST(test_erase_uses_blocks_where_aligned);
    RUN_TEST(test_program_splits_at_pages_and_reads_back);
    RUN_TEST(test_non_blocking_erase);
    RUN_TEST(test_stuck_busy_times_out_and_kicks);
    return UNITY_END();
}
