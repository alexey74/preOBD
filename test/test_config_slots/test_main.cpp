// test_config_slots — which of the STM32 config store's two flash copies
// loads (src/config/flash_slots.h, OTA_PLAN.md §6 D1).

#include <unity.h>

#include "../../src/config/flash_slots.h"

void setUp() {}
void tearDown() {}

static ConfigSlotTrailer trailer(uint32_t seq, uint32_t crc) {
    ConfigSlotTrailer t = { CONFIG_SLOT_MAGIC, seq, crc, ~seq };
    return t;
}

void test_valid_trailer() {
    ConfigSlotTrailer t = trailer(7, 0x1234);
    TEST_ASSERT_TRUE(configSlotValid(t, 0x1234));
    TEST_ASSERT_FALSE(configSlotValid(t, 0x1235));            // image changed
    t.seqInv ^= 1;
    TEST_ASSERT_FALSE(configSlotValid(t, 0x1234));            // torn trailer
    ConfigSlotTrailer erased = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
    TEST_ASSERT_FALSE(configSlotValid(erased, 0xFFFFFFFF));   // never written
}

void test_pick_newest_valid() {
    TEST_ASSERT_EQUAL_INT(-1, configSlotPick(false, 0, false, 0));
    TEST_ASSERT_EQUAL_INT(0, configSlotPick(true, 5, false, 9));
    TEST_ASSERT_EQUAL_INT(1, configSlotPick(false, 9, true, 5));
    TEST_ASSERT_EQUAL_INT(1, configSlotPick(true, 5, true, 6));
    TEST_ASSERT_EQUAL_INT(0, configSlotPick(true, 6, true, 5));
}

void test_pick_survives_wrap() {
    TEST_ASSERT_EQUAL_INT(1, configSlotPick(true, 0xFFFFFFFF, true, 0));
    TEST_ASSERT_EQUAL_INT(0, configSlotPick(true, 1, true, 0xFFFFFFFE));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_valid_trailer);
    RUN_TEST(test_pick_newest_valid);
    RUN_TEST(test_pick_survives_wrap);
    return UNITY_END();
}
