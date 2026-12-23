// Native unit test: float switch polarity (#730).
//
// Both sensors read 1 = level OK, 0 = level low (#729). The pin has the
// internal pull-up and the switch goes to ground: open = HIGH, closed = LOW.
//   FLOAT_SWITCH_NO closes on low level: open = OK.
//   FLOAT_SWITCH_NC opens on low level:  closed = OK, and an open circuit
//                                        (broken wire) reads low.
#include <unity.h>
#include <Arduino.h>
#include <string.h>

#include "../../src/sensors/drivers/digital/float_switch.cpp"

// The init's debug line goes to a null sink
MessageAPI msg;
LogFilter::LogFilter() {}
TransportInterface* messageSink(MessagePlane, bool) { return nullptr; }
size_t MessageStream::info(const char*, const char*, ...) { return 0; }

static const uint8_t PIN = 7;

void setUp(void) { memset(stubPinMode, 0, sizeof(stubPinMode)); }
void tearDown(void) {}

static Input switchOn(uint8_t pin) {
    Input in;
    memset(&in, 0, sizeof(in));
    in.pin = pin;
    return in;
}

static void test_init_uses_pullup(void) {
    Input in = switchOn(PIN);
    initFloatSwitch(&in);
    TEST_ASSERT_EQUAL_UINT8(INPUT_PULLUP, stubPinMode[PIN]);
}

static void test_no_open_is_ok_closed_is_low(void) {
    Input in = switchOn(PIN);
    stubPinInput[PIN] = HIGH;   // open (and: nothing wired)
    readFloatSwitchNO(&in);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, in.value);
    stubPinInput[PIN] = LOW;    // closed: level low
    readFloatSwitchNO(&in);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, in.value);
}

static void test_nc_closed_is_ok_open_is_low(void) {
    Input in = switchOn(PIN);
    stubPinInput[PIN] = LOW;    // closed: level OK
    readFloatSwitchNC(&in);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, in.value);
    stubPinInput[PIN] = HIGH;   // open: level low, or a broken wire
    readFloatSwitchNC(&in);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, in.value);
}

// Same pin state, opposite meaning: the only difference between the two.
static void test_variants_disagree_on_every_pin_state(void) {
    Input no = switchOn(PIN), nc = switchOn(PIN);
    for (int level = LOW; level <= HIGH; level++) {
        stubPinInput[PIN] = level;
        readFloatSwitchNO(&no);
        readFloatSwitchNC(&nc);
        TEST_ASSERT_EQUAL_FLOAT(1.0f, no.value + nc.value);
    }
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_init_uses_pullup);
    RUN_TEST(test_no_open_is_ok_closed_is_low);
    RUN_TEST(test_nc_closed_is_ok_open_is_low);
    RUN_TEST(test_variants_disagree_on_every_pin_state);
    return UNITY_END();
}
