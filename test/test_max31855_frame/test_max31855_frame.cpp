// The MAX31855's reply: temperatures, faults, and a chip that isn't there (#767)
#include <unity.h>
#include "../../src/sensors/drivers/thermocouples/max31855_frame.h"

void setUp() {}
void tearDown() {}

// Probe in quarter degrees, chip in sixteenths, fault bits
static uint32_t frame(int probe4, int chip16, uint32_t fault = 0) {
    return ((uint32_t)(probe4 & 0x3FFF) << 18) | (fault ? 0x10000u : 0) |
           ((uint32_t)(chip16 & 0xFFF) << 4) | fault;
}

void test_temperatures() {
    TEST_ASSERT_EQUAL_FLOAT(20.5f, max31855Celsius(0x01481550));      // bench, probe at 20.5
    TEST_ASSERT_EQUAL_FLOAT(1350.0f, max31855Celsius(frame(5400, 400)));
    TEST_ASSERT_EQUAL_FLOAT(-0.25f, max31855Celsius(frame(-1, 0)));
    TEST_ASSERT_EQUAL_FLOAT(-200.0f, max31855Celsius(frame(-800, 320)));
}

void test_a_probe_at_zero_still_reads() {
    TEST_ASSERT_EQUAL_FLOAT(0.0f, max31855Celsius(frame(0, 336)));    // chip at 21
    TEST_ASSERT_EQUAL_FLOAT(0.0f, max31855Celsius(frame(0, 1)));
}

void test_faults() {
    TEST_ASSERT_TRUE(isnan(max31855Celsius(0x7FFD2201)));             // bench, no probe
    for (uint32_t f = 1; f < 8; f++) TEST_ASSERT_TRUE(isnan(max31855Celsius(frame(80, 336, f))));
}

void test_no_chip() {
    TEST_ASSERT_TRUE(isnan(max31855Celsius(0x00000000)));             // data line held low
    TEST_ASSERT_TRUE(isnan(max31855Celsius(0xFFFFFFFF)));             // pulled up, undriven
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_temperatures);
    RUN_TEST(test_a_probe_at_zero_still_reads);
    RUN_TEST(test_faults);
    RUN_TEST(test_no_chip);
    return UNITY_END();
}
