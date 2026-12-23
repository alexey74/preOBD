/*
 * float_switch.cpp - Digital Float Switch Reading
 *
 * Float/level switches, e.g. coolant or oil level. The switch is wired from
 * the pin to ground; the pin's internal pull-up holds it HIGH while the
 * switch is open.
 *
 * Both sensors return the same contract (#729, #730):
 *   1.0 = level OK
 *   0.0 = level low
 *
 * FLOAT_SWITCH_NO - normally open, closes on low level (the usual warning-lamp
 *                   sender). Open = OK. An open circuit (no switch, broken
 *                   wire) therefore reads OK.
 * FLOAT_SWITCH_NC - normally closed, opens on low level. Closed = OK. An open
 *                   circuit reads low, so a broken wire raises the alarm.
 */

#include "../../../config.h"
#include "../../../core/platform.h"
#include "../../../inputs/input.h"
#include "../../../core/message_api.h"
#include "../../../core/log_tags.h"

// ===== INITIALIZATION =====

/**
 * Initialize a float switch (either polarity): input with the internal
 * pull-up, so an open switch reads HIGH.
 *
 * @param ptr  Pointer to Input structure containing pin configuration
 */
void initFloatSwitch(Input* ptr) {
    pinMode(ptr->pin, INPUT_PULLUP);
    msg.debug.info(TAG_SENSOR, "Digital input on pin %d for %s", ptr->pin, ptr->abbrName);
}

// ===== READING =====

// 1.0 while the switch is open (pull-up), 0.0 while it is closed to ground.
static float floatSwitchOpen(Input* ptr) {
    return (float)digitalRead(ptr->pin);
}

/**
 * FLOAT_SWITCH_NO: closes on low level.
 * Open (HIGH) = 1.0 level OK, closed (LOW) = 0.0 level low.
 */
void readFloatSwitchNO(Input* ptr) {
    ptr->value = floatSwitchOpen(ptr);
}

/**
 * FLOAT_SWITCH_NC: opens on low level.
 * Closed (LOW) = 1.0 level OK, open (HIGH) = 0.0 level low.
 */
void readFloatSwitchNC(Input* ptr) {
    ptr->value = 1.0f - floatSwitchOpen(ptr);
}
