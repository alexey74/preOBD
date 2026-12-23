// test_ota_recv — receiving firmware.ota into NOR staging (lib/ota_common
// ota_recv, OTA_PLAN.md §6): manifest checks before any write, in-order data,
// the final hash and image check, resume after a reset, and a power cut at
// every flash operation of a whole transfer.
#include <unity.h>

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "ota_app.h"
#include "ota_hash.h"
#include "ota_image.h"
#include "ota_journal.h"
#include "ota_recv.h"
#include "ota_sim.h"
#include "ota_test_image.h"

static const uint8_t kBoard = OTA_BOARD_FEATHER_F405;
static Img g_img;
static uint8_t g_man[OTA_MANIFEST_SIZE];

// What scripts/ota_image.py manifest() writes.
static void make_manifest(uint8_t* m, const Img& im, uint8_t board, uint16_t minBl) {
    memset(m, 0, OTA_MANIFEST_SIZE);
    memcpy(m, "POTA", 4);
    m[4] = OTA_MANIFEST_VERSION;
    m[5] = board;
    put32(m + 8, im.total);
    ota_sha256_t c;
    ota_sha256_init(&c);
    ota_sha256_update(&c, im.data, im.total);
    ota_sha256_final(&c, m + 12);
    m[44] = 0; m[45] = 19; put16(m + 46, 0); put32(m + 48, 1200);
    put16(m + 52, minBl);
}

static ota_journal_t g_j;
static ota_recv_t g_r;

void setUp() {
    sim_reset();
    ota_journal_load(&kSimFlash, &g_j);
    memset(&g_r, 0, sizeof g_r);
}
void tearDown() {}

// The app's loop: poll until the receiver stops erasing (or verifying), or
// reports an outcome.
static ota_rx_result_t pump() {
    while (g_r.active && g_r.phase != OTA_RXP_DATA) {
        ota_rx_result_t res = ota_recv_poll(&kSimFlash, &g_j, &g_r, kBoard);
        if (res != OTA_RX_OK) return res;
    }
    return OTA_RX_OK;
}

// Send `img` from r.received on, `chunk` bytes at a time, polling between
// sends as the loop would; returns the transfer's outcome.
static ota_rx_result_t send_img(const Img& img, uint32_t chunk) {
    for (int guard = 0; guard < 100000; ++guard) {
        if (!g_r.active) return OTA_RX_NOT_STARTED;
        ota_rx_result_t p = ota_recv_poll(&kSimFlash, &g_j, &g_r, kBoard);
        if (p != OTA_RX_OK) return p;
        if (g_r.phase != OTA_RXP_DATA) continue;
        uint32_t n = img.total - g_r.received < chunk ? img.total - g_r.received : chunk;
        ota_rx_result_t res = ota_recv_data(&kSimFlash, &g_j, &g_r, g_r.received,
                                            img.data + g_r.received, n, kBoard);
        if (res != OTA_RX_OK && res != OTA_RX_WAIT) return res;
    }
    return OTA_RX_FLASH;   // never finished
}
static ota_rx_result_t send_rest(uint32_t chunk) { return send_img(g_img, chunk); }

void test_manifest_parse() {
    ota_manifest_t m;
    TEST_ASSERT_TRUE(ota_manifest_parse(g_man, &m));
    TEST_ASSERT_EQUAL_UINT32(g_img.total, m.length);
    TEST_ASSERT_EQUAL_UINT8(kBoard, m.board_id);
    TEST_ASSERT_EQUAL_UINT8(19, m.ver_minor);
    TEST_ASSERT_EQUAL_UINT32(1200, m.ver_build);
    uint8_t bad[OTA_MANIFEST_SIZE];
    memcpy(bad, g_man, sizeof bad); bad[0] = 'X';
    TEST_ASSERT_FALSE(ota_manifest_parse(bad, &m));
    memcpy(bad, g_man, sizeof bad); bad[4] = 2;    // a newer manifest format
    TEST_ASSERT_FALSE(ota_manifest_parse(bad, &m));
}

void test_whole_transfer_stages() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, g_j.cur.state);        // nothing written yet
    TEST_ASSERT_EQUAL(0, g_sim.ops);
    TEST_ASSERT_EQUAL(OTA_RX_OK, pump());                 // manifest stored, slot erased
    TEST_ASSERT_EQUAL(OTA_ST_RECEIVING, g_j.cur.state);
    TEST_ASSERT_EQUAL(OTA_RX_DONE, send_rest(64));
    TEST_ASSERT_EQUAL(OTA_ST_STAGED, g_j.cur.state);
    TEST_ASSERT_EQUAL_MEMORY(g_img.sha, g_j.cur.hash_a, 8);
    TEST_ASSERT_EQUAL_MEMORY(g_img.data, g_sim.nor + OTA_NOR_STAGING, g_img.total);
    TEST_ASSERT_EQUAL(0, g_sim.busy_violations);
}

void test_data_waits_while_erasing() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_RX_WAIT, ota_recv_data(&kSimFlash, &g_j, &g_r, 0, g_img.data, 64, kBoard));
    TEST_ASSERT_EQUAL_UINT32(0, g_r.received);
    TEST_ASSERT_EQUAL(OTA_RX_OK, pump());
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_data(&kSimFlash, &g_j, &g_r, 0, g_img.data, 64, kBoard));
    TEST_ASSERT_EQUAL(0, g_sim.busy_violations);
}

void test_refused_before_any_write() {
    uint8_t m[OTA_MANIFEST_SIZE];
    make_manifest(m, g_img, OTA_BOARD_PREOBD_V1, 1);
    TEST_ASSERT_EQUAL(OTA_RX_WRONG_BOARD, ota_recv_begin(&kSimFlash, &g_j, &g_r, m, kBoard, 1));
    make_manifest(m, g_img, kBoard, 2);
    TEST_ASSERT_EQUAL(OTA_RX_OLD_BOOTLOADER, ota_recv_begin(&kSimFlash, &g_j, &g_r, m, kBoard, 1));
    make_manifest(m, g_img, kBoard, 1);
    put32(m + 8, OTA_SLOT_SIZE + 1);
    TEST_ASSERT_EQUAL(OTA_RX_TOO_BIG, ota_recv_begin(&kSimFlash, &g_j, &g_r, m, kBoard, 1));
    m[0] = 0;
    TEST_ASSERT_EQUAL(OTA_RX_BAD_MANIFEST, ota_recv_begin(&kSimFlash, &g_j, &g_r, m, kBoard, 1));
    TEST_ASSERT_EQUAL(0, g_sim.ops);
    TEST_ASSERT_EQUAL(OTA_RX_NOT_STARTED,
                      ota_recv_data(&kSimFlash, &g_j, &g_r, 0, g_img.data, 64, kBoard));
}

void test_out_of_order_refused() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_RX_OK, pump());
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_data(&kSimFlash, &g_j, &g_r, 0, g_img.data, 64, kBoard));
    TEST_ASSERT_EQUAL(OTA_RX_BAD_OFFSET,
                      ota_recv_data(&kSimFlash, &g_j, &g_r, 128, g_img.data + 128, 64, kBoard));
    TEST_ASSERT_EQUAL_UINT32(64, g_r.received);   // the sender reads where to go on
    TEST_ASSERT_EQUAL(OTA_RX_TOO_BIG,
                      ota_recv_data(&kSimFlash, &g_j, &g_r, 64, g_img.data, g_img.total, kBoard));
}

void test_corrupt_byte_refused_at_end() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    g_img.data[5000] ^= 0x40;
    ota_rx_result_t res = send_rest(64);
    g_img.data[5000] ^= 0x40;
    TEST_ASSERT_EQUAL(OTA_RX_BAD_IMAGE, res);
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, g_j.cur.state);
}

void test_image_for_other_board_refused_at_end() {
    // A manifest that lies about the board: the image's own TLV still decides.
    Img* other = new Img;
    build_image(other, 50000, 77, OTA_BOARD_PREOBD_V1);
    uint8_t m[OTA_MANIFEST_SIZE];
    make_manifest(m, *other, kBoard, 1);
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, m, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_RX_BAD_IMAGE, send_img(*other, other->total));
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, g_j.cur.state);
    delete other;
}

void test_resume_after_reset() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_RX_OK, pump());
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_data(&kSimFlash, &g_j, &g_r, 0, g_img.data, 150000, kBoard));
    // Reset: RAM gone, the journal says where the last commit was.
    memset(&g_r, 0, sizeof g_r);
    ota_journal_load(&kSimFlash, &g_j);
    TEST_ASSERT_TRUE(ota_recv_resume(&kSimFlash, &g_j, &g_r));
    TEST_ASSERT_EQUAL_UINT32(2 * OTA_RECV_COMMIT, g_r.received);
    // The sender starts again with the same manifest and carries on there.
    memset(&g_r, 0, sizeof g_r);
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL_UINT32(2 * OTA_RECV_COMMIT, g_r.received);
    TEST_ASSERT_EQUAL(OTA_RX_DONE, send_rest(4096));
    TEST_ASSERT_EQUAL(OTA_ST_STAGED, g_j.cur.state);
}

void test_busy_and_abort() {
    TEST_ASSERT_EQUAL(OTA_RX_OK, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_EQUAL(OTA_RX_DONE, send_rest(4096));
    TEST_ASSERT_TRUE(ota_recv_abort(&kSimFlash, &g_j, &g_r));
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, g_j.cur.state);
    ota_rec_t rec = ota_journal_next(&g_j, OTA_ST_INSTALL_REQUESTED);
    TEST_ASSERT_TRUE(ota_journal_append(&kSimFlash, &g_j, &rec));
    TEST_ASSERT_EQUAL(OTA_RX_BUSY, ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1));
    TEST_ASSERT_FALSE(ota_recv_abort(&kSimFlash, &g_j, &g_r));
    TEST_ASSERT_EQUAL(OTA_ST_INSTALL_REQUESTED, g_j.cur.state);
}

// A power cut at every erase/program of a whole transfer; after each, the
// "reset" board reloads the journal and the sender begins again. It must
// always end STAGED with the exact image.
static jmp_buf g_jb;

static bool transfer_once(long cut) {
    g_sim.cut_at = cut;
    g_sim.rng = (uint32_t)cut * 2654435761u + 3u;
    g_sim.cut_jmp = &g_jb;
    memset(&g_r, 0, sizeof g_r);
    ota_journal_load(&kSimFlash, &g_j);
    if (setjmp(g_jb)) return false;   // power lost
    if (ota_recv_begin(&kSimFlash, &g_j, &g_r, g_man, kBoard, 1) != OTA_RX_OK) return false;
    return send_rest(1024) == OTA_RX_DONE;
}

void test_power_cut_sweep() {
    sim_reset();
    TEST_ASSERT_TRUE(transfer_once(-1));
    long total = g_sim.ops;
    for (long cut = 1; cut <= total; ++cut) {
        sim_reset();
        bool done = transfer_once(cut);
        TEST_ASSERT_FALSE_MESSAGE(done, "the cut should have landed");
        g_sim.ops = 0;
        TEST_ASSERT_TRUE_MESSAGE(transfer_once(-1), "resume after the cut failed");
        TEST_ASSERT_EQUAL(OTA_ST_STAGED, g_j.cur.state);
        TEST_ASSERT_EQUAL_MEMORY(g_img.data, g_sim.nor + OTA_NOR_STAGING, g_img.total);
        TEST_ASSERT_EQUAL(0, g_sim.busy_violations);
    }
    char msg[64];
    snprintf(msg, sizeof msg, "%ld cut points", total);
    TEST_MESSAGE(msg);
}

int main(int, char**) {
    build_image(&g_img, 200000, 11, kBoard);
    make_manifest(g_man, g_img, kBoard, 1);
    UNITY_BEGIN();
    RUN_TEST(test_manifest_parse);
    RUN_TEST(test_whole_transfer_stages);
    RUN_TEST(test_data_waits_while_erasing);
    RUN_TEST(test_refused_before_any_write);
    RUN_TEST(test_out_of_order_refused);
    RUN_TEST(test_corrupt_byte_refused_at_end);
    RUN_TEST(test_image_for_other_board_refused_at_end);
    RUN_TEST(test_resume_after_reset);
    RUN_TEST(test_busy_and_abort);
    RUN_TEST(test_power_cut_sweep);
    return UNITY_END();
}
