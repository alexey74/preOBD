// Native unit test: the longest loop() pass (src/core/loop_stats.*, #741).
#include <unity.h>

#include "../../src/core/loop_stats.cpp"

void setUp(void) { loopStatsReset(); s_command = false; }
void tearDown(void) {}

static void expect(uint32_t normal, uint32_t command) {
    TEST_ASSERT_EQUAL_UINT32(normal, loopStatsLongestUs());
    TEST_ASSERT_EQUAL_UINT32(command, loopStatsLongestCommandUs());
}

static void test_first_tick_counts_nothing(void) {
    loopStatsTick(5000000);      // setup() took 5 s: not a pass
    expect(0, 0);
}

static void test_keeps_the_longest(void) {
    loopStatsTick(1000);
    loopStatsTick(1500);
    loopStatsTick(4500);
    loopStatsTick(4600);
    expect(3000, 0);
}

static void test_command_pass_is_kept_apart(void) {
    loopStatsTick(0);
    loopStatsTick(200);
    loopStatsNoteCommand();
    loopStatsTick(48200);
    loopStatsTick(48500);        // the note covers one pass only
    expect(300, 48000);
}

static void test_reset_leaves_out_the_pass_that_reset(void) {
    loopStatsTick(0);
    loopStatsTick(9000);
    loopStatsReset();            // RUN typed: setMode(), then the console's note
    loopStatsNoteCommand();
    expect(0, 0);
    loopStatsTick(90000);
    expect(0, 0);
    loopStatsTick(90700);
    expect(700, 0);
}

static void test_micros_wrap(void) {
    loopStatsTick(0xFFFFFF00UL);
    loopStatsTick(0x00000100UL);
    expect(0x200, 0);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_first_tick_counts_nothing);
    RUN_TEST(test_keeps_the_longest);
    RUN_TEST(test_command_pass_is_kept_apart);
    RUN_TEST(test_reset_leaves_out_the_pass_that_reset);
    RUN_TEST(test_micros_wrap);
    return UNITY_END();
}
