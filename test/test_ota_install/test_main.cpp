// Native power-cut simulator for the STM32 OTA install (OTA_PLAN.md §5, M1).
//
// The proof of power-loss safety. A whole update is played out on simulated
// flash: the app stages an image, pre-copies its backup, requests the
// install; the bootloader installs it; the new image confirms itself (GOOD)
// or keeps crashing until it is rolled back (BAD). One clean run counts every
// erase and program; then the run is repeated once per operation with the
// power cut at exactly that operation, and each time the board must end up
// running an intact old or new image, with the right config, having never
// jumped into anything else.
#include <unity.h>

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "ota_app.h"
#include "ota_boot.h"
#include "ota_hash.h"
#include "ota_image.h"
#include "ota_journal.h"
#include "ota_sim.h"

static const uint8_t kBoard = OTA_BOARD_FEATHER_F405;

#include "ota_test_image.h"

static Img g_old, g_new, g_other;

// ---- World -----------------------------------------------------------------

static uint8_t* int_at(uint32_t addr) { return g_sim.intf + (addr - OTA_INT_FLASH_BASE); }

static void cfg_pattern(uint8_t* out, uint8_t seed) {
    for (uint32_t i = 0; i < OTA_CFG_SIZE; ++i) out[i] = (uint8_t)(seed + i * 13);
}
static uint8_t g_cfg_old[OTA_CFG_SIZE], g_cfg_new[OTA_CFG_SIZE];

enum Which { W_NONE = -1, W_OLD = 0, W_NEW = 1, W_OTHER = 2 };

// Byte-for-byte against the known images (all valid), so no hashing here:
// the sweeps run thousands of updates.
static int which_app() {
    const Img* imgs[3] = {&g_old, &g_new, &g_other};
    for (int i = 0; i < 3; ++i) {
        if (memcmp(int_at(OTA_APP_SLOT_ADDR), imgs[i]->data, imgs[i]->total) == 0) return i;
    }
    return W_NONE;
}

// The new firmware migrates the config on boot: it rewrites both config
// sectors, through the simulated flash so a cut can land here too.
static void app_write_config(const uint8_t* cfg) {
    for (int s = 0; s < 2; ++s) {
        int sector = OTA_CFG_FIRST_SECTOR + s;
        uint32_t base = ota_int_sector_addr(sector);
        kSimFlash.int_erase(nullptr, sector);
        for (uint32_t o = 0; o < 0x4000u; o += 256) {
            kSimFlash.int_program(nullptr, base + o, cfg + s * 0x4000u + o, 256);
        }
    }
}

static OtaSim g_snap;

// Old image running and confirmed, its config in place, the new image staged.
static void build_world() {
    sim_reset();
    memcpy(int_at(OTA_APP_SLOT_ADDR), g_old.data, g_old.total);
    memcpy(int_at(OTA_CFG_ADDR), g_cfg_old, OTA_CFG_SIZE);
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_rec_t r = ota_journal_next(&j, OTA_ST_CONFIRMED);
    memcpy(r.hash_a, g_old.sha, 8);
    TEST_ASSERT_TRUE(ota_journal_append(&kSimFlash, &j, &r));
    memcpy(g_sim.nor + OTA_NOR_STAGING, g_new.data, g_new.total);
    TEST_ASSERT_EQUAL(OTA_R_NONE, ota_app_mark_staged(&kSimFlash, &j, kBoard));
    g_snap = g_sim;
}

// ---- One update, start to finish, with at most one power cut ----------------

enum Scenario { GOOD, BAD };

struct Result {
    int  final_which;    // what ran last
    int  new_boots;      // times the new image was started
    bool stayed;         // the bootloader found nothing to boot
    bool bad_jump;       // jumped into something that isn't old or new
    bool app_error;      // an app-side step failed outright
    bool livelock;
};
static Result g_res;
static jmp_buf g_jb;
static int g_boots;

static void run(Scenario sc, long cut) {
    g_sim = g_snap;
    g_sim.ops = 0;
    g_sim.cut_at = cut;
    g_sim.rng = (uint32_t)cut * 2654435761u + 7u;
    g_sim.cut_jmp = &g_jb;
    memset(&g_res, 0, sizeof g_res);
    g_res.final_which = W_NONE;
    g_boots = 0;

    static volatile uint8_t retries;
    setjmp(g_jb);   // a power cut lands here: the board starts again
    retries = 0;    // ...and RAM, the retry count included, starts over
    while (++g_boots < 60) {
        ota_boot_action_t act = ota_boot_run(&kSimFlash, kBoard, retries);
        if (act == OTA_BOOT_RETRY) { retries = retries + 1; continue; }   // the bootloader resets
        retries = 0;
        if (act == OTA_BOOT_STAY) {
            g_res.stayed = true;
            return;
        }
        int w = which_app();
        if (w != W_OLD && w != W_NEW) {
            g_res.bad_jump = true;
            return;
        }
        ota_journal_t j;
        ota_journal_load(&kSimFlash, &j);

        if (w == W_NEW) {
            g_res.new_boots++;
            // The flag the old firmware set rides through to the test boot.
            if (j.cur.state == OTA_ST_TESTING && !(j.cur.arg & OTA_ARG_NEEDS_LINK)) g_res.app_error = true;
            app_write_config(g_cfg_new);
            if (sc == BAD) continue;   // crashes before confirming
            if (!ota_app_confirm(&kSimFlash, &j)) g_res.app_error = true;
            g_res.final_which = W_NEW;
            return;
        }

        switch (j.cur.state) {
        case OTA_ST_STAGED: {
            ota_backup_job_t job;
            if (!ota_backup_begin(&kSimFlash, &j, &job)) { g_res.app_error = true; return; }
            int rc;
            while ((rc = ota_backup_step(&kSimFlash, &j, &job)) == 0) {}
            if (rc < 0) { g_res.app_error = true; return; }
        }
            /* fall through */
        case OTA_ST_BACKUP_READY:
            if (!ota_app_request_install(&kSimFlash, &j, OTA_ARG_NEEDS_LINK)) { g_res.app_error = true; return; }
            continue;   // SYSTEM UPDATE INSTALL resets
        case OTA_ST_ROLLED_BACK:
            ota_app_ack(&kSimFlash, &j);
            g_res.final_which = W_OLD;
            return;
        default:
            g_res.final_which = W_OLD;
            return;
        }
    }
    g_res.livelock = true;
}

static void check_good(long cut) {
    char msg[64];
    snprintf(msg, sizeof msg, "GOOD, cut at op %ld", cut);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_sim.busy_violations, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.stayed, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.bad_jump, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.app_error, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.livelock, msg);
    TEST_ASSERT_EQUAL_MESSAGE(W_NEW, g_res.final_which, msg);
    TEST_ASSERT_TRUE_MESSAGE(g_res.new_boots >= 1 && g_res.new_boots <= OTA_MAX_TEST_BOOTS, msg);
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL_MESSAGE(OTA_ST_CONFIRMED, j.cur.state, msg);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(g_new.sha, j.cur.hash_a, 8, msg);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(g_cfg_new, int_at(OTA_CFG_ADDR), OTA_CFG_SIZE, msg);
}

static void check_bad(long cut) {
    char msg[64];
    snprintf(msg, sizeof msg, "BAD, cut at op %ld", cut);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_sim.busy_violations, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.stayed, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.bad_jump, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.app_error, msg);
    TEST_ASSERT_FALSE_MESSAGE(g_res.livelock, msg);
    TEST_ASSERT_EQUAL_MESSAGE(W_OLD, g_res.final_which, msg);
    TEST_ASSERT_TRUE_MESSAGE(g_res.new_boots <= OTA_MAX_TEST_BOOTS, msg);
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL_MESSAGE(OTA_ST_IDLE, j.cur.state, msg);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(g_cfg_old, int_at(OTA_CFG_ADDR), OTA_CFG_SIZE, msg);
}

static void sweep(Scenario sc) {
    g_sim_bootloader_writes = 0;
    build_world();
    run(sc, -1);
    long total = g_sim.ops;
    if (sc == GOOD) {
        check_good(-1);
        TEST_ASSERT_EQUAL(1, g_res.new_boots);
    } else {
        check_bad(-1);
        TEST_ASSERT_EQUAL(OTA_MAX_TEST_BOOTS, g_res.new_boots);
    }
    for (long cut = 1; cut <= total; ++cut) {
        run(sc, cut);
        if (sc == GOOD) check_good(cut);
        else check_bad(cut);
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, g_sim_bootloader_writes, "the bootloader's sectors were written");
    printf("%s: %ld operations, a power cut at each one survived\n", sc == GOOD ? "GOOD" : "BAD", total);
}

// ---- Tests -----------------------------------------------------------------

void setUp() {}
void tearDown() {}

static void test_good_update_survives_a_cut_anywhere() { sweep(GOOD); }
static void test_bad_update_rolls_back_after_a_cut_anywhere() { sweep(BAD); }

static void test_usb_upload_during_test_boots_wins() {
    build_world();
    run(GOOD, -1);
    // Put the new image back into TESTING, then flash a third one over USB.
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_rec_t r = ota_journal_next(&j, OTA_ST_TESTING);
    r.n = 1;
    TEST_ASSERT_TRUE(ota_journal_append(&kSimFlash, &j, &r));
    memcpy(int_at(OTA_APP_SLOT_ADDR), g_other.data, g_other.total);
    TEST_ASSERT_EQUAL(OTA_BOOT_JUMP, ota_boot_run(&kSimFlash, kBoard, 0));
    TEST_ASSERT_EQUAL(W_OTHER, which_app());
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL(OTA_ST_CONFIRMED, j.cur.state);
    TEST_ASSERT_EQUAL_MEMORY(g_other.sha, j.cur.hash_a, 8);
}

static void test_usb_upload_in_steady_state_is_left_alone() {
    build_world();
    memcpy(int_at(OTA_APP_SLOT_ADDR), g_other.data, g_other.total);
    TEST_ASSERT_EQUAL(OTA_BOOT_JUMP, ota_boot_run(&kSimFlash, kBoard, 0));
    TEST_ASSERT_EQUAL(W_OTHER, which_app());   // never "restored" over
}

static void test_corrupt_staging_is_refused_and_old_keeps_running() {
    build_world();
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_backup_job_t job;
    TEST_ASSERT_TRUE(ota_backup_begin(&kSimFlash, &j, &job));
    while (ota_backup_step(&kSimFlash, &j, &job) == 0) {}
    TEST_ASSERT_TRUE(ota_app_request_install(&kSimFlash, &j, OTA_ARG_NEEDS_LINK));
    g_sim.nor[OTA_NOR_STAGING + 0x8000] ^= 0x40;   // damaged after staging
    TEST_ASSERT_EQUAL(OTA_BOOT_JUMP, ota_boot_run(&kSimFlash, kBoard, 0));
    TEST_ASSERT_EQUAL(W_OLD, which_app());
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, j.cur.state);
    TEST_ASSERT_EQUAL(OTA_R_STAGING_INVALID, j.cur.arg);
}

static void test_wrong_board_image_is_never_staged() {
    sim_reset();
    Img* other_board = &g_other;   // rebuilt below for board 2
    build_image(other_board, 5000, 99, OTA_BOARD_PREOBD_V1);
    memcpy(g_sim.nor + OTA_NOR_STAGING, other_board->data, other_board->total);
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL(OTA_R_WRONG_BOARD, ota_app_mark_staged(&kSimFlash, &j, kBoard));
    build_image(&g_other, 90 * 1024, 3, kBoard);   // restore for the other tests
}

static void test_install_needs_a_backup_first() {
    build_world();
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_FALSE(ota_app_request_install(&kSimFlash, &j, OTA_ARG_NEEDS_LINK));   // STAGED, no backup yet
}

// A USB upload after the backup was made: the backup no longer matches what
// runs, so the state goes back to STAGED and the new image is backed up.
void test_usb_upload_after_backup_redoes_the_backup() {
    build_world();
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_backup_job_t job;
    TEST_ASSERT_TRUE(ota_backup_begin(&kSimFlash, &j, &job));
    while (ota_backup_step(&kSimFlash, &j, &job) == 0) {}
    TEST_ASSERT_EQUAL(OTA_ST_BACKUP_READY, j.cur.state);
    TEST_ASSERT_FALSE(ota_app_recheck_backup(&kSimFlash, &j));    // still the same image
    memset(int_at(OTA_APP_SLOT_ADDR), 0xFF, 0x20000);
    memcpy(int_at(OTA_APP_SLOT_ADDR), g_other.data, g_other.total); // USB upload
    TEST_ASSERT_TRUE(ota_app_recheck_backup(&kSimFlash, &j));
    TEST_ASSERT_EQUAL(OTA_ST_STAGED, j.cur.state);
    TEST_ASSERT_EQUAL_MEMORY(g_new.sha, j.cur.hash_a, 8);           // still the staged image
    TEST_ASSERT_TRUE(ota_backup_begin(&kSimFlash, &j, &job));
    while (ota_backup_step(&kSimFlash, &j, &job) == 0) {}
    TEST_ASSERT_EQUAL(OTA_ST_BACKUP_READY, j.cur.state);
    TEST_ASSERT_EQUAL_MEMORY(g_other.sha, j.cur.hash_b, 8);
    TEST_ASSERT_TRUE(ota_app_request_install(&kSimFlash, &j, OTA_ARG_NEEDS_LINK));
}

static void test_corrupt_app_slot_restores_backup_without_touching_config() {
    build_world();
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_backup_job_t job;
    TEST_ASSERT_TRUE(ota_backup_begin(&kSimFlash, &j, &job));
    while (ota_backup_step(&kSimFlash, &j, &job) == 0) {}
    memcpy(int_at(OTA_CFG_ADDR), g_cfg_new, OTA_CFG_SIZE);   // config changed since
    memset(int_at(OTA_APP_SLOT_ADDR + g_old.total - 40), 0xFF, 40);   // trailer lost
    TEST_ASSERT_EQUAL(OTA_BOOT_JUMP, ota_boot_run(&kSimFlash, kBoard, 0));
    TEST_ASSERT_EQUAL(W_OLD, which_app());
    TEST_ASSERT_EQUAL_MEMORY(g_cfg_new, int_at(OTA_CFG_ADDR), OTA_CFG_SIZE);
}

// Internal flash that keeps failing mid-rollback (a worn or protected
// sector): the bootloader retries a few times, then gives the rollback up
// instead of looping, and a USB upload afterwards boots.
static void test_rollback_that_keeps_failing_gives_up_and_usb_recovers() {
    build_world();
    ota_journal_t j;
    ota_journal_load(&kSimFlash, &j);
    ota_backup_job_t job;
    TEST_ASSERT_TRUE(ota_backup_begin(&kSimFlash, &j, &job));
    while (ota_backup_step(&kSimFlash, &j, &job) == 0) {}
    memset(int_at(OTA_APP_SLOT_ADDR + g_old.total - 40), 0xFF, 40);   // slot corrupt: restore
    g_sim.int_fails = true;

    uint8_t retries = 0;
    ota_boot_action_t act;
    int boots = 0;
    while ((act = ota_boot_run(&kSimFlash, kBoard, retries)) == OTA_BOOT_RETRY) {
        ++retries;
        TEST_ASSERT_TRUE_MESSAGE(++boots < 20, "retried forever");
    }
    TEST_ASSERT_EQUAL(OTA_MAX_RETRIES, retries);
    TEST_ASSERT_EQUAL(OTA_BOOT_STAY, act);     // nothing intact to run: USB DFU
    ota_journal_load(&kSimFlash, &j);
    TEST_ASSERT_EQUAL(OTA_ST_IDLE, j.cur.state);
    TEST_ASSERT_EQUAL(OTA_R_ROLLBACK_FAILED, j.cur.arg);

    // The user uploads over USB; the next start runs it, no restore over it.
    g_sim.int_fails = false;
    for (int s = OTA_APP_FIRST_SECTOR; s < OTA_APP_FIRST_SECTOR + 2; ++s)
        memset(int_at(ota_int_sector_addr(s)), 0xFF, ota_int_sector_size(s));
    memcpy(int_at(OTA_APP_SLOT_ADDR), g_other.data, g_other.total);
    TEST_ASSERT_EQUAL(OTA_BOOT_JUMP, ota_boot_run(&kSimFlash, kBoard, 0));
    TEST_ASSERT_EQUAL_MEMORY(g_other.data, int_at(OTA_APP_SLOT_ADDR), g_other.total);
}

static void test_journal_survives_cuts_while_wrapping() {
    // 300 appends cross both 128-record sectors twice. Cut at every op.
    static jmp_buf jb;
    static long total;
    static int committed;
    for (long cut = -1; cut == -1 || cut <= total; ++cut) {
        sim_reset();
        g_sim.cut_at = cut;
        g_sim.rng = (uint32_t)cut * 40503u + 1u;
        g_sim.cut_jmp = &jb;
        committed = 0;
        if (setjmp(jb) == 0) {
            ota_journal_t j;
            ota_journal_load(&kSimFlash, &j);
            for (int i = 0; i < 300; ++i) {
                ota_rec_t r = ota_journal_next(&j, (ota_state_t)(i % OTA_ST_COUNT));
                r.arg = (uint32_t)i;
                TEST_ASSERT_TRUE(ota_journal_append(&kSimFlash, &j, &r));
                committed = i + 1;
            }
        }
        if (cut == -1) total = g_sim.ops;
        ota_journal_t j;
        ota_journal_load(&kSimFlash, &j);
        // The last committed record, or the torn one if it happened to land whole.
        TEST_ASSERT_TRUE(j.cur.seq == (uint32_t)committed || j.cur.seq == (uint32_t)committed + 1);
        if (committed > 0 && j.cur.seq == (uint32_t)committed) {
            TEST_ASSERT_EQUAL_UINT32(committed - 1, j.cur.arg);
        }
        // And it keeps working afterwards.
        uint32_t before = j.cur.seq;
        ota_rec_t r = ota_journal_next(&j, OTA_ST_IDLE);
        TEST_ASSERT_TRUE(ota_journal_append(&kSimFlash, &j, &r));
        ota_journal_load(&kSimFlash, &j);
        TEST_ASSERT_EQUAL_UINT32(before + 1, j.cur.seq);
    }
}

int main(int, char**) {
    build_image(&g_old, 70 * 1024, 1, kBoard);     // sectors 4-5
    build_image(&g_new, 100 * 1024, 2, kBoard);    // sectors 4-5, larger than old
    build_image(&g_other, 90 * 1024, 3, kBoard);
    cfg_pattern(g_cfg_old, 0x11);
    cfg_pattern(g_cfg_new, 0x77);

    UNITY_BEGIN();
    RUN_TEST(test_good_update_survives_a_cut_anywhere);
    RUN_TEST(test_bad_update_rolls_back_after_a_cut_anywhere);
    RUN_TEST(test_usb_upload_during_test_boots_wins);
    RUN_TEST(test_usb_upload_in_steady_state_is_left_alone);
    RUN_TEST(test_corrupt_staging_is_refused_and_old_keeps_running);
    RUN_TEST(test_wrong_board_image_is_never_staged);
    RUN_TEST(test_install_needs_a_backup_first);
    RUN_TEST(test_usb_upload_after_backup_redoes_the_backup);
    RUN_TEST(test_corrupt_app_slot_restores_backup_without_touching_config);
    RUN_TEST(test_rollback_that_keeps_failing_gives_up_and_usb_recovers);
    RUN_TEST(test_journal_survives_cuts_while_wrapping);
    return UNITY_END();
}
