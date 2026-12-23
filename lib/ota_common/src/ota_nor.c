/*
 * ota_nor.c - see ota_nor.h.
 */
#include "ota_nor.h"

#define CMD_WREN        0x06u
#define CMD_RDSR        0x05u
#define CMD_READ        0x03u
#define CMD_PP          0x02u
#define CMD_SE_4K       0x20u
#define CMD_BE_64K      0xD8u
#define CMD_JEDEC       0x9Fu
#define CMD_RELEASE_PD  0xABu

#define SR_WIP          0x01u
#define SR_WEL          0x02u

/* Poll budget. A status read is 2 bytes on the wire, a few us even at 8 MHz,
 * so this is well over the 2 s a 64 KB block erase may take (datasheet max). */
#define POLL_LIMIT      4000000ul

static void cmd_addr(const ota_nor_bus_t *b, uint8_t cmd, uint32_t addr) {
    uint8_t h[4] = { cmd, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr };
    b->xfer(b->ctx, h, 0, 4);
}

static void cmd1(const ota_nor_bus_t *b, uint8_t cmd) {
    b->select(b->ctx, true);
    b->xfer(b->ctx, &cmd, 0, 1);
    b->select(b->ctx, false);
}

static uint8_t status(const ota_nor_bus_t *b) {
    uint8_t tx[2] = { CMD_RDSR, 0xFF }, rx[2] = { 0, 0 };
    b->select(b->ctx, true);
    b->xfer(b->ctx, tx, rx, 2);
    b->select(b->ctx, false);
    return rx[1];
}

static bool wait_ready(const ota_nor_bus_t *b) {
    for (unsigned long i = 0; i < POLL_LIMIT; ++i) {
        if (!(status(b) & SR_WIP)) return true;
        if ((i & 0x3FFu) == 0 && b->kick) b->kick(b->ctx);
    }
    return false;
}

static bool write_enable(const ota_nor_bus_t *b) {
    cmd1(b, CMD_WREN);
    return (status(b) & SR_WEL) != 0;
}

uint32_t ota_nor_init(const ota_nor_bus_t *b) {
    uint8_t tx[4] = { CMD_JEDEC, 0xFF, 0xFF, 0xFF }, rx[4] = { 0 };
    cmd1(b, CMD_RELEASE_PD);
    /* tRES1 is 3-30 us; a few status reads cover it. */
    for (int i = 0; i < 16; ++i) (void)status(b);
    b->select(b->ctx, true);
    b->xfer(b->ctx, tx, rx, 4);
    b->select(b->ctx, false);
    return ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8) | rx[3];
}

uint32_t ota_nor_capacity(uint32_t jedec) {
    uint8_t cc = (uint8_t)jedec;
    if (jedec == 0 || jedec == 0xFFFFFFu || cc < 0x11 || cc > 0x18) return 0;
    return 1ul << cc;
}

void ota_nor_read(const ota_nor_bus_t *b, uint32_t addr, uint8_t *dst, uint32_t len) {
    if (len == 0) return;
    b->select(b->ctx, true);
    cmd_addr(b, CMD_READ, addr);
    b->xfer(b->ctx, 0, dst, len);
    b->select(b->ctx, false);
}

bool ota_nor_program(const ota_nor_bus_t *b, uint32_t addr, const uint8_t *src, uint32_t len) {
    while (len) {
        uint32_t room = OTA_NOR_PAGE - (addr % OTA_NOR_PAGE);
        uint32_t n = len < room ? len : room;
        if (!write_enable(b)) return false;
        b->select(b->ctx, true);
        cmd_addr(b, CMD_PP, addr);
        b->xfer(b->ctx, src, 0, n);
        b->select(b->ctx, false);
        if (!wait_ready(b)) return false;
        addr += n; src += n; len -= n;
    }
    return true;
}

bool ota_nor_erase_start(const ota_nor_bus_t *b, uint32_t addr, uint32_t size) {
    uint8_t cmd;
    if (size == OTA_NOR_BLOCK && (addr % OTA_NOR_BLOCK) == 0) cmd = CMD_BE_64K;
    else if (size == 0x1000u && (addr % 0x1000u) == 0)       cmd = CMD_SE_4K;
    else return false;
    if (!write_enable(b)) return false;
    b->select(b->ctx, true);
    cmd_addr(b, cmd, addr);
    b->select(b->ctx, false);
    return true;
}

bool ota_nor_busy(const ota_nor_bus_t *b) {
    return (status(b) & SR_WIP) != 0;
}

bool ota_nor_erase(const ota_nor_bus_t *b, uint32_t addr, uint32_t size) {
    if ((addr | size) & 0xFFFu) return false;
    while (size) {
        uint32_t unit = ((addr % OTA_NOR_BLOCK) == 0 && size >= OTA_NOR_BLOCK) ? OTA_NOR_BLOCK : 0x1000u;
        if (!ota_nor_erase_start(b, addr, unit)) return false;
        if (!wait_ready(b)) return false;
        addr += unit; size -= unit;
    }
    return true;
}
