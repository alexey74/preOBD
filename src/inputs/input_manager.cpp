/*
 * input_manager.cpp - Input Configuration & Management Implementation
 */

#include <math.h>  // isnan
#include <string.h>
 #include "../config.h"
#include "input_manager.h"
#include "pressure_reference.h"
#include "../config/input_store.h"    // inputStoreSetProbeExclusion (#402 step 2)
#include "measurement_compat.h"
#include "../config/system_config.h"  // ROUTE_MASK_ALL / OutputId enum
#include "../buses/pinctrl/board_pins.h"
#include "../buses/pinctrl/pin_label.h"   // formatPinLabel (#740 refusal)
#include "../core/message_api.h"
#include "../core/far_string.h"           // FTXT
#include "../core/log_tags.h"
#include "../sensors/application_presets.h"
#include "../sensors/sensor_library.h"
#include "../sensors/units_registry.h"  // UNITS_NOT_FOUND
#include "../buses/pinctrl/pin_registry.h"
#include "../buses/pinctrl/pin_owner.h"
#include "../buses/bus_needs.h"
#include "../buses/bus_manager.h"
#include "../rules/rules_manager.h"  // rulesResetTables + rule/action table helpers

#ifndef FLASHMEM   // Teensy-only attribute: cold code in flash, not RAM1
#define FLASHMEM
#endif

// ===== GLOBAL STATE =====
Input inputs[MAX_INPUTS];
uint8_t numActiveInputs = 0;

// True once inputs[] is the ground truth (sentinel-filled by initInputManager()
// and then loaded, successfully or not). BSS-zero (false) before that — which
// is the honest starting state: on cold start inputs[] hasn't been touched yet,
// so reading it would answer every pin "held" (pin 0) or "not held" (everything
// else) at random, neither of which is the truth (#385). See inputHoldsPin()
// below for the dispatch this drives.
static bool inputsTableIsLive = false;

// Exposes inputsTableIsLive to ASSERT_INPUTS_TABLE_LIVE() (input_manager.h)
// for callers outside this TU — the debug/native-test-only guard other
// pre-config consumers (broadcasters, etc.) call before reading
// inputs[]/rules[]/actions[] directly (#368/#369).
bool inputsTableIsLiveForAssert() { return inputsTableIsLive; }

// Production accessor for the same flag, for input_store.cpp's inputHoldsPin()
// (#402 step 2): that dispatch is a real runtime decision (§12.2 source 2),
// not a debug assert, so it gets its own properly-named accessor rather than
// overloading inputsTableIsLiveForAssert() — which stays compiled out on a
// release build and must not gain a production caller.
bool inputManagerTableIsLive() { return inputsTableIsLive; }

// ===== INITIALIZATION =====
bool initInputManager() {
    // Clear all inputs
    memset(inputs, 0, sizeof(inputs));
    numActiveInputs = 0;
#if INCLUDE_RULES_ENGINE
    // Empty the BSS-zeroed control tables up front: id==0 is a valid record id, so
    // an unstamped table looks full of phantom rule/action #0. loadInputConfig()
    // below is validate-before-mutate (it only touches the tables once a valid
    // store is confirmed), so cold-boot safety with a blank/invalid EEPROM relies
    // on this reset, not on the loader (#296 B2).
    rulesResetTables();
#endif

    // Initialize with invalid values
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        inputs[i].pin = 0xFF;  // Invalid pin
        inputs[i].applicationIndex = 0;  // 0 = NONE
        inputs[i].sensorIndex = 0;       // 0 = NONE
    }

    // Try to load from EEPROM
    bool eepromLoaded = loadInputConfig();
    if (!eepromLoaded) {
        msg.debug.info(TAG_CONFIG, "No valid config in EEPROM - starting with blank configuration");
    }

    // inputs[] is now the ground truth — sentinel-filled above and either
    // loaded from a valid store or left blank by a rejected one. Either way
    // it is the authoritative live answer from here on; inputHoldsPin()
    // switches off the boot-window EEPROM pre-scan (#385).
    inputsTableIsLive = true;

    return eepromLoaded;
}

// ===== HELPER FUNCTIONS =====

/**
 * Find an input configuration by its physical pin number.
 * @param pin  Pin number (use A0, A1, etc. for analog pins)
 * @return Pointer to Input struct, or nullptr if pin not configured
 */
Input* getInputByPin(uint8_t pin) {
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        if (inputs[i].pin == pin) {
            return &inputs[i];
        }
    }
    return nullptr;
}

Input* requireInput(uint8_t pin) {
    Input* input = getInputByPin(pin);
    if (!input) {
        msg.control.println(F("ERROR: Input not configured"));
        msg.control.println(F("  Hint: INFO <pin> to inspect, or SET <pin> SENSOR <name> to configure"));
    }
    return input;
}

/**
 * Find an input configuration by its array index.
 * @param index  Array index (0 to MAX_INPUTS-1)
 * @return Pointer to Input struct, or nullptr if index out of range
 * @note  Unlike getInputByPin(), this returns even unconfigured slots
 */
Input* getInputByIndex(uint8_t index) {
    if (index < MAX_INPUTS) {
        return &inputs[index];
    }
    return nullptr;
}

/**
 * Get the array index for a given pin number.
 * @param pin  Pin number to search for
 * @return Array index (0 to MAX_INPUTS-1), or 0xFF if not found
 */
uint8_t getInputIndex(uint8_t pin) {
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        if (inputs[i].pin == pin) {
            return i;
        }
    }
    return 0xFF;  // Not found
}

/**
 * Find the first unused slot in the inputs array.
 * @return Array index of free slot, or 0xFF if array is full
 */
static uint8_t findFreeSlot() {
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        if (inputs[i].pin == 0xFF) {
            return i;
        }
    }
    return 0xFF;  // No free slots
}

/**
 * Validate a CANDIDATE input configuration.
 *
 * Takes the fields it judges by value rather than an Input* on purpose: it is
 * called BEFORE anything is written to the slot, so a refusal costs nothing to
 * undo. See the setInputApplication() contract in input_manager.h (#361/#364).
 *
 * @param pin           pin the candidate wants
 * @param self          the input already occupying `pin`, or nullptr for a new
 *                      one — skipped in the conflict scan so an existing input
 *                      never collides with itself
 * @param alarmEnabled  candidate flags.alarm
 * @param minValue      candidate alarm minimum (standard units)
 * @param maxValue      candidate alarm maximum (standard units)
 *
 * Checks for:
 * - Pin ownership conflicts — registry (bus/system pin/action) AND other
 *   configured inputs, both via the one predicate (#384/#385)
 * - Alarm threshold sanity (min < max)
 * Returns true if valid, false if errors found
 */
static bool validateInputConfig(uint8_t pin, const Input* self,
                                bool alarmEnabled, float minValue, float maxValue) {
    // One door for pin ownership (#384). This used to be TWO checks here: a
    // registry-only lookup that deliberately skipped the input probe (no
    // self-exclusion existed, so a candidate re-validating its OWN unchanged
    // pin would see itself and misreport a conflict), plus a hand-rolled
    // other-input scan that duplicated exactly what the probe already knows.
    // inputStoreSetProbeExclusion() closes that gap by identity (see its
    // declaration in config/input_store.h) — set immediately before the
    // call, cleared immediately after so the exclusion never leaks into an
    // unrelated one. The excluded pointer itself lives in input_store.cpp,
    // behind inputHoldsPin() — this is a setter call, not a direct write,
    // now that the two live in different translation units (#402 step 2).
    inputStoreSetProbeExclusion(self);
    const bool conflict = pinsConflict(&pin, 1, PIN_RANK_INPUT, "candidate input");
    inputStoreSetProbeExclusion(nullptr);
    if (conflict) return false;

    // Check alarm threshold sanity (only if alarms enabled)
    if (alarmEnabled) {
        if (minValue >= maxValue) {
            msg.control.print(F("ERROR: Invalid alarm range ("));
            msg.control.print(minValue);
            msg.control.print(F(" >= "));
            msg.control.print(maxValue);
            msg.control.println(F(")"));
            return false;
        }
    }

    return true;
}

// ===== CONFIGURATION FUNCTIONS =====

bool allocateInputSlot(uint8_t pin) {
    if (getInputByPin(pin) != nullptr) return true;  // already exists
    uint8_t slot = findFreeSlot();
    if (slot == 0xFF) {
        msg.control.print(F("ERROR: No free input slots (max "));
        msg.control.print(MAX_INPUTS);
        msg.control.println(F(" inputs)"));
        msg.control.println(F("  Hint: Use 'CLEAR <pin>' to remove an existing input"));
        return false;
    }
    memset(&inputs[slot], 0, sizeof(Input));
    inputs[slot].pin = pin;
    numActiveInputs++;
    return true;
}

Input* createCanImportInput(uint8_t pin) {
    uint8_t canSensor = getSensorIndexByName("CAN_IMPORT");
    if (canSensor == 0) return nullptr;

    const bool isNew = (getInputByPin(pin) == nullptr);
    if (!allocateInputSlot(pin)) return nullptr;
    Input* input = getInputByPin(pin);
    if (!isNew) {
        // What setInputApplication() resets on the normal path
        input->applicationIndex = 0;
        input->obd2pid = 0;
        input->obd2length = 0;
        input->minValue = 0;
        input->maxValue = 0;
    }
    // Can't refuse: the index resolves and app NONE matches any sensor
    if (!setInputSensor(pin, canSensor)) {
        if (isNew) freeInputSlot(pin);
        return nullptr;
    }
    input->routeMask = ROUTE_MASK_ALL;
    input->flags.display = true;
    input->flags.alarm = false;
    input->flags.isEnabled = true;
    input->divider_ratio = 1.0f;
    return input;
}

FLASHMEM bool isCanPin(uint8_t pin) {
    return pin >= PIN_CAN_BASE && pin <= PIN_CAN_MAX;
}

FLASHMEM bool isCanImportInput(const Input& in) {
    const uint8_t canSensor = getSensorIndexByName("CAN_IMPORT");
    return isCanPin(in.pin) && canSensor != 0 && in.sensorIndex == canSensor;
}

// PROGMEM array, not F(): F() is a bare cast on Teensy 4 (literal in RAM1)
static const char PSTR_CAN_PIN_REFUSAL[] PROGMEM =
    "ERROR: SET CAN <pid> makes CAN:n inputs; then only APPLICATION changes";

FLASHMEM void printCanPinRefusal() {
    msg.control.println((const __FlashStringHelper*)PSTR_CAN_PIN_REFUSAL);
}

// Each sensor names the kind of pin it needs (pinTypeRequirement), and only a
// pin of that kind fits (#740, #744):
//   PIN_ANALOG  -> one of the board's analog pins (board_pins.h). On the
//                  ESP32-S3 the list holds only ADC1: ADC2 can't be read while
//                  the radio runs. The pin is compared, not its spelling, so a
//                  digital-number name of an analog pin (Teensy 14 = A0) fits.
//   PIN_DIGITAL -> a pin with digital I/O: not an I2C:n / CAN:n slot, not an
//                  ADC-only pin (Teensy 3.6 A10/A11/A21/A22).
//   PIN_I2C     -> an I2C:n slot: the sensor reads over the bus, not a pin.
// A sensor that reads no pin fits anywhere: NONE and placeholders (no read
// function) and CAN_IMPORT (reads the bus), all tagged PIN_ANALOG.
static FLASHMEM PinTypeRequirement sensorPinKind(const SensorInfo* s) {
    return (PinTypeRequirement)pgm_read_byte(&s->pinTypeRequirement);
}

FLASHMEM bool sensorFitsPin(uint8_t sensorIndex, uint8_t pin) {
    const SensorInfo* s = getSensorByIndex(sensorIndex);
    if (s == nullptr) return true;   // an unknown sensor is refused elsewhere
    if (pgm_read_ptr(&s->readFunction) == nullptr) return true;
    if ((CalibrationType)pgm_read_byte(&s->calibrationType) == CAL_CAN_IMPORT) return true;
    switch (sensorPinKind(s)) {
        case PIN_ANALOG:  return analogIndexForPin(pin) >= 0;
        case PIN_DIGITAL: return boardHasDigitalPin(pin);
        case PIN_I2C:     return pin >= PIN_I2C_BASE && pin <= PIN_I2C_MAX;
    }
    return true;
}

FLASHMEM bool sensorReadsOverI2C(uint8_t sensorIndex) {
    const SensorInfo* s = getSensorByIndex(sensorIndex);
    return s != nullptr && sensorPinKind(s) == PIN_I2C;
}

FLASHMEM void printSensorPinNeed(uint8_t sensorIndex) {
    const SensorInfo* s = getSensorByIndex(sensorIndex);
    switch (s ? sensorPinKind(s) : PIN_ANALOG) {
        case PIN_DIGITAL: msg.control.print(FTXT("a digital pin")); break;
        case PIN_I2C:     msg.control.print(FTXT("an I2C slot")); break;
        default:          msg.control.print(FTXT("an analog pin")); break;
    }
}

FLASHMEM void printSensorPinRefusal(uint8_t sensorIndex, uint8_t pin) {
    char label[8];
    formatPinLabel(pin, label, sizeof(label));
    const char* name = getSensorNameByIndex(sensorIndex);
    msg.control.print(FTXT("ERROR: "));
    if (name) msg.control.print((const __FlashStringHelper*)name);
    if (sensorReadsOverI2C(sensorIndex)) {
        msg.control.print(FTXT(" reads over I2C, so it takes an I2C slot, not pin "));
        msg.control.println(label);
        msg.control.print(FTXT("  Use: SET I2C <application> "));
        if (name) msg.control.print((const __FlashStringHelper*)name);
        msg.control.println();
        return;
    }
    msg.control.print(FTXT(" needs "));
    printSensorPinNeed(sensorIndex);
    msg.control.print(FTXT("; "));
    msg.control.print(label);
    const SensorInfo* s = getSensorByIndex(sensorIndex);
    if (s == nullptr || sensorPinKind(s) != PIN_ANALOG) {
        msg.control.println(FTXT(" is not one on this board"));
        return;
    }
    if (analogPinCount() == 0) {
        msg.control.println(FTXT(" is not one (this board has none)"));
        return;
    }
    msg.control.print(FTXT(" is not one on this board (analog pins: A0-A"));
    msg.control.print(analogPinCount() - 1);
    msg.control.println(FTXT(")"));
}

FLASHMEM PidAppVerdict setCanImportApplication(uint8_t pin, uint8_t appIndex) {
    Input* input = getInputByPin(pin);
    if (input == nullptr || !isCanImportInput(*input)) return PID_APP_NOT_STANDARD;
    const PidAppVerdict v = canImportInputAdmits(*input, appIndex);
    if (v == PID_APP_OK) input->applicationIndex = appIndex;   // and nothing else
    return v;
}

void freeInputSlot(uint8_t pin) {
    // Wipe the whole slot, not just the pin: findFreeSlot() recycles on
    // pin == 0xFF alone, so anything left behind here (notably
    // flags.isEnabled and a stale readFunction) would be inherited by the
    // next occupant of the slot. See #361.
    //
    // clearInput() is exactly that wipe, and it *recounts* numActiveInputs
    // rather than decrementing. Recounting is what the count means -- it is
    // an enabled-count, defined that way by loadInputConfig() and the JSON
    // import -- and it keeps this helper correct no matter where a caller
    // fails relative to the increment.
    clearInput(pin);
}

bool setInputApplication(uint8_t pin, uint8_t appIndex, uint8_t sensorIndex) {
    // A CAN:n pin holds only what SET CAN builds (#640): a preset here swapped
    // the CAN_IMPORT sensor out and dropped the decode, or built an analog
    // input on a virtual pin. setCanImportApplication() changes a CAN
    // import's application.
    if (isCanPin(pin)) {
        printCanPinRefusal();
        return false;
    }

    // Find or create input
    Input* input = getInputByPin(pin);
    bool isNewInput = (input == nullptr);

    // ---- ADMISSION PHASE ------------------------------------------------
    // Everything that can say "no" runs here, BEFORE a single byte is written
    // to the input table. That is what makes the "a refusal changes nothing"
    // contract in input_manager.h structural rather than a revert each error
    // path has to remember to perform. Populate-then-validate previously left
    // a new slot enabled with a null readFunction (#361/#353, faulted the
    // board) and an existing input half-rewritten with the new application's
    // units/PID and force-enabled (#364).

    // Resolve the preset BEFORE claiming a slot. Claiming first meant this
    // early return either leaked an uncounted slot or, if it released one,
    // decremented a count that isn't incremented until further below.
    const ApplicationPreset* flashPreset = getApplicationByIndex(appIndex);
    if (flashPreset == nullptr) {
        msg.control.println(F("ERROR: Invalid Type"));
        return false;
    }

    // Load entire preset into RAM (cleaner than scattered pgm_read_* calls)
    ApplicationPreset preset;
    loadApplicationPreset(flashPreset, &preset);

    // The alarm flag the candidate would carry — validateInputConfig only looks
    // at the min/max band when it's armed, so it has to match what the commit
    // phase below writes.
#if INCLUDE_RULES_ENGINE
    const bool candidateAlarm = false;
#else
    const bool candidateAlarm = preset.defaultAlarmEnabled;
#endif
    if (!validateInputConfig(pin, input, candidateAlarm,
                             preset.defaultMinValue, preset.defaultMaxValue)) {
        return false;
    }

    // Resolve the sensor now as well: the caller's, else the preset's default.
    // setInputSensor() runs AFTER the commit phase, and every one of its
    // failure modes is judged here first -- that is what lets the commit phase
    // be infallible (an existing input has no slot to free and nothing to
    // revert to). Installing the caller's sensor directly, rather than the
    // default and then the caller's, means a default that doesn't fit the pin
    // never stands in between (#740: SET 11 COOLANT_TEMP MAX6675 on a pin with
    // no ADC, SET I2C AMBIENT_TEMP BME280).
    const bool sensorGiven = (sensorIndex != 0);
    if (!sensorGiven) sensorIndex = preset.defaultSensor;
    if (getSensorByIndex(sensorIndex) == nullptr) {
        msg.control.println(F("ERROR: Invalid Sensor Type"));
        return false;
    }

    // Measurement-type compatibility (#383), one predicate shared with
    // setInputSensor() below. A well-formed preset's own default sensor
    // always matches its expectedMeasurementType by construction; for it this
    // is a tripwire against a future preset table entry that doesn't.
    if (!sensorMatchesApplication(sensorIndex, appIndex)) {
        if (sensorGiven) msg.control.println(F("ERROR: Sensor/application measurement type mismatch"));
        else msg.control.println(F("ERROR: Application preset's default sensor does not match its measurement type"));
        return false;
    }

    // The sensor must be able to use this pin (#740, #744), as setInputSensor()
    // judges it. Only the preset's default can be refused on its own account:
    // the user didn't name it, so say how to name another.
    if (!sensorFitsPin(sensorIndex, pin)) {
        printSensorPinRefusal(sensorIndex, pin);
        // An I2C default already got its "Use: SET I2C ..." line: naming
        // another sensor for this pin would point the other way.
        if (!sensorGiven && !sensorReadsOverI2C(sensorIndex)) {
            msg.control.println(FTXT("  Give the sensor too: SET <pin> <application> <sensor>"));
        }
        return false;
    }

    if (isNewInput) {
        uint8_t slot = findFreeSlot();
        if (slot == 0xFF) {
            msg.control.print(F("ERROR: No free input slots (max "));
            msg.control.print(MAX_INPUTS);
            msg.control.println(F(" inputs)"));
            msg.control.println(F("  Hint: Use 'CLEAR <pin>' to remove an existing input"));
            return false;
        }
        input = &inputs[slot];
        memset(input, 0, sizeof(Input));
        input->pin = pin;
    }

    // ---- COMMIT PHASE ---------------------------------------------------
    // Past this point nothing may fail; do not add a `return false` below.

    // Apply preset to input
    input->applicationIndex = appIndex;

    // Read abbreviation and label from PROGMEM pointers
    // (loadApplicationPreset copies the struct, but string pointers still point to PROGMEM)
    strncpy_P(input->abbrName, preset.abbreviation, sizeof(input->abbrName) - 1);
    input->abbrName[sizeof(input->abbrName) - 1] = '\0';

    if (preset.label) {
        strncpy_P(input->displayName, preset.label, sizeof(input->displayName) - 1);
    } else {
        strncpy_P(input->displayName, preset.name, sizeof(input->displayName) - 1);
    }
    input->displayName[sizeof(input->displayName) - 1] = '\0';

    // Don't set sensorIndex yet - let setInputSensor() do it
    // (This allows sensorChanged check to work correctly; sensorIndex was
    // resolved and validated in the admission phase above.)
    input->unitsIndex = preferredUnitsForApplication(appIndex);

    // CRITICAL: Store min/max in STANDARD UNITS (no conversion!)
    // Preset already has values in Celsius, bar, volts, etc.
    input->minValue = preset.defaultMinValue;
    input->maxValue = preset.defaultMaxValue;

    input->obd2pid = preset.obd2pid;
    input->obd2length = preset.obd2length;
    // App-seeded alarms are now control-engine Rules (§11.5): the caller
    // (set_application) seeds a default Rule from the template. Don't also arm
    // the legacy per-input alarm, or the threshold would be enforced twice.
    // (candidateAlarm resolves that build-flag choice once, above, so the
    // validator and this assignment can never disagree.)
    input->flags.alarm = candidateAlarm;
    input->flags.display = preset.defaultDisplayEnabled;
    input->flags.isEnabled = true;
    input->flags.useCustomCalibration = false;  // Use preset calibration
    input->routeMask = ROUTE_MASK_ALL;   // routed to every output by default
    input->divider_ratio = 1.0f;                // Default to no divider

    // (Legacy alarm context removed — set_application seeds a control-engine
    // Rule from the template instead, §11.5.)

    // Increment count if this is a new input
    if (isNewInput) {
        numActiveInputs++;
    }

    // Set up sensor (function pointers + calibration)
    // This also sets input->sensorIndex. It cannot fail here: the slot exists
    // and sensorIndex was resolved during admission. The guard stays as a
    // tripwire in case a future failure mode is added to setInputSensor() --
    // and it must free the slot, because an enabled slot with a null
    // readFunction is exactly the #361 fault.
    if (!setInputSensor(pin, sensorIndex)) {
        if (isNewInput) freeInputSlot(pin);
        return false;
    }
    return true;
}

bool inputHonorsDivider(const Input* input) {
    if (input == nullptr) return false;
    // Ask the sensor library, not input->calibrationType: that field tracks the
    // last custom CAL profile applied (and CAL PRESET doesn't restore it), while
    // the read function — and so whether the divider is applied — is fixed by
    // the sensor. CAL_LINEAR <-> readLinearSensor is pinned by a native test.
    const SensorInfo* flash = getSensorByIndex(input->sensorIndex);
    if (flash == nullptr) return false;
    SensorInfo info;
    loadSensorInfo(flash, &info);
    return info.calibrationType == CAL_LINEAR;
}

bool setInputSensor(uint8_t pin, uint8_t sensorIndex) {
    Input* input = requireInput(pin);
    if (!input) return false;

    // A CAN:n pin takes only the CAN_IMPORT sensor (#640): any other drops
    // the decode and reads a virtual pin. CAN_IMPORT itself stays allowed for
    // createCanImportInput() and JSON import, which install the decode after
    // (the CLI refuses even that: this clears useCustomCalibration).
    if (isCanPin(pin) && sensorIndex != getSensorIndexByName("CAN_IMPORT")) {
        printCanPinRefusal();
        return false;
    }

    // ---- ADMISSION PHASE ------------------------------------------------
    // Get Sensor info from flash
    const SensorInfo* flashInfo = getSensorByIndex(sensorIndex);
    if (flashInfo == nullptr) {
        msg.control.println(F("ERROR: Invalid Sensor Type"));
        return false;
    }

    // Measurement-type compatibility (#383): this is the real enforcement
    // point. An input with an application already assigned (the normal
    // case -- SENSOR can only target an existing input, see requireInput())
    // cannot be pointed at a sensor that measures something else. This is
    // what closes the CLI two-step gap (SET <pin> APPLICATION <x> then
    // SET <pin> SENSOR <y-of-a-different-type>) and, via
    // importInputFromJSON()'s setInputApplication()+setInputSensor() pair,
    // the JSON import gap too -- both call this same function.
    if (!sensorMatchesApplication(sensorIndex, input->applicationIndex)) {
        msg.control.println(F("ERROR: Sensor/application measurement type mismatch"));
        return false;
    }

    // The sensor must be able to use this pin (#740, #744): an analog sensor
    // needs an ADC pin, a digital one a digital pin, an I2C one an I2C slot.
    // Before, any pin the board has was accepted (an analog sensor read a
    // floating ADC2 pin on the ESP32-S3; a thermocouple on I2C:0 drove a pin
    // number the board doesn't have).
    if (!sensorFitsPin(sensorIndex, pin)) {
        printSensorPinRefusal(sensorIndex, pin);
        return false;
    }

    // Load entire sensor info into RAM
    SensorInfo info;
    loadSensorInfo(flashInfo, &info);

    // ---- COMMIT PHASE -----------------------------------------------------
    // Nothing below this point may fail.

    // Check if sensor is actually changing (to avoid redundant init)
    bool sensorChanged = (input->sensorIndex != sensorIndex);

    // The old sensor lets go of the pin first (#652): read before sensorIndex
    // is overwritten, and whether or not the new sensor has an init.
    if (sensorChanged) releaseSensorPin(input);

    // Apply sensor info to input. A new sensor's first reading is still to
    // come: the old one's value must not stand in for it (#732)
    if (sensorChanged) input->flags.hasReading = 0;
    input->sensorIndex = sensorIndex;
    input->readFunction = info.readFunction;
    input->measurementType = info.measurementType;
    input->calibrationType = info.calibrationType;

    // Point to calibration in PROGMEM (don't copy to RAM unless custom)
    input->presetCalibration = info.defaultCalibration;
    input->flags.useCustomCalibration = false;

    // Call sensor-specific initialization function only if sensor changed
    // (Prevents duplicate init when setting same sensor twice)
    if (sensorChanged && info.initFunction) {
        info.initFunction(input);
    }

    // The record is legitimate either way — don't fail the assignment — but if
    // this sensor needs a bus that isn't up (no explicit selection AND no
    // build-time WIRING declaration, #377), it cannot read yet. Tell the user
    // what to run. Same guidance as the boot diagnosis (main.cpp), through the
    // same rate-limited helper, so the two paths cannot drift apart.
    uint8_t needs = busNeedsForSensorIndex(sensorIndex);
    if ((needs & BUS_NEED_I2C) && !getActiveI2C()) reportNoI2CBus();
    if ((needs & BUS_NEED_SPI) && !getActiveSPI()) reportNoSPIBus();

    return true;
}

uint8_t preferredUnitsFor(MeasurementType type, uint8_t fallback) {
    uint8_t sys = UNITS_NOT_FOUND;
    switch (type) {
        case MEASURE_TEMPERATURE: sys = systemConfig.defaultTempUnits;  break;
        case MEASURE_PRESSURE:    sys = systemConfig.defaultPressUnits; break;
        case MEASURE_ELEVATION:   sys = systemConfig.defaultElevUnits;  break;
        case MEASURE_SPEED:       sys = systemConfig.defaultSpeedUnits; break;
        default:                  break;
    }
    // Each candidate is checked, so a stale or corrupt stored index never
    // reaches an input (#458)
    if (unitsMatchMeasurement(sys, type)) return sys;
    if (unitsMatchMeasurement(fallback, type)) return fallback;
    return defaultUnitsForMeasurement(type);
}

uint8_t preferredUnitsForApplication(uint8_t appIndex) {
    const ApplicationPreset* preset = getApplicationByIndex(appIndex);
    if (preset == nullptr) return 0;
    return preferredUnitsFor(inputMeasurementType(SENSOR_NONE, appIndex),
                             READ_APP_DEFAULT_UNITS(preset));
}

bool setInputAbbr(uint8_t pin, const char* abbr) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    strncpy(input->abbrName, abbr, sizeof(input->abbrName) - 1);
    input->abbrName[sizeof(input->abbrName) - 1] = '\0';
    return true;
}

bool setInputDisplayName(uint8_t pin, const char* displayName) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    strncpy(input->displayName, displayName, sizeof(input->displayName) - 1);
    input->displayName[sizeof(input->displayName) - 1] = '\0';
    return true;
}

bool setInputUnits(uint8_t pin, uint8_t unitsIndex) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;
    // A unit of another quantity would run e.g. the °F factor+offset over a
    // value in bar on every display/log path (#458). Callers print the reason.
    if (!unitsMatchMeasurement(unitsIndex, inputMeasurementTypeOf(*input))) {
        return false;
    }

    input->unitsIndex = unitsIndex;
    return true;
}

bool setInputAlarmRange(uint8_t pin, float minValue, float maxValue) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    // Validate range (allow both to be 0 for disabled alarms)
    if (minValue >= maxValue && !(minValue == 0 && maxValue == 0)) {
        msg.control.print(F("ERROR: Min alarm ("));
        msg.control.print(minValue);
        msg.control.print(F(") must be less than max alarm ("));
        msg.control.print(maxValue);
        msg.control.println(F(")"));
        return false;
    }

    // Validate against sensor capabilities
    const SensorInfo* sensorInfo = getSensorByIndex(input->sensorIndex);
    if (sensorInfo && input->sensorIndex != 0) {  // Skip validation for SENSOR_NONE
        // Check if alarm range exceeds sensor's physical capabilities
        if (minValue < sensorInfo->minValue || maxValue > sensorInfo->maxValue) {
            msg.control.print(F("WARNING: Alarm range ("));
            msg.control.print(minValue);
            msg.control.print(F(" - "));
            msg.control.print(maxValue);
            msg.control.print(F(") exceeds sensor capability ("));
            msg.control.print(sensorInfo->minValue);
            msg.control.print(F(" - "));
            msg.control.print(sensorInfo->maxValue);

            // Print sensor name for clarity
            char sensorName[32];
            strcpy_P(sensorName, (const char*)sensorInfo->name);
            msg.control.print(F(") for "));
            msg.control.println(sensorName);

            // Don't fail - allow the user to set it, but warn them
            // This is useful for sensors that might be replaced or for edge cases
        }
    }

    // Store in STANDARD UNITS (caller's responsibility to provide correct units)
    input->minValue = minValue;
    input->maxValue = maxValue;
    return true;
}

bool setInputOBD(uint8_t pin, uint8_t pid, uint8_t length) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->obd2pid = pid;
    input->obd2length = length;
    return true;
}

bool enableInput(uint8_t pin, bool enable) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.isEnabled = enable;
    return true;
}

bool enableInputAlarm(uint8_t pin, bool enable) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    // Idempotent: only (re)arm on an actual flag transition. Re-initializing on
    // every call would reset an already-armed alarm back to ALARM_INIT/warmup
    // and clear faultStartTime/isInAlarm — so a periodic config re-sync that
    // re-issues SET <pin> ALARM ENABLE could keep an alarm perpetually in
    // warmup and prevent it from ever firing (and would silently suppress a
    // live alarm). The EEPROM load path already arms the context on boot, so
    // there is no "flag true but DISABLED" state to recover here.
    if (input->flags.alarm == enable) return true;

    input->flags.alarm = enable;  // dead field (alarms are Rules); retained for json compat
    return true;
}

bool enableInputDisplay(uint8_t pin, bool enable) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.display = enable;
    return true;
}

bool setInputAlarmWarmup(uint8_t pin, uint16_t warmupTime_ms) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->alarmContext.warmupTime_ms = warmupTime_ms;
    return true;
}

bool setInputAlarmPersist(uint8_t pin, uint16_t persistTime_ms) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->alarmContext.persistTime_ms = persistTime_ms;
    return true;
}

bool setInputRoute(uint8_t pin, uint8_t outputId, bool enable) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    if (outputId >= 8 * sizeof(input->routeMask)) return false;  // one bit per output id

    if (enable) {
        input->routeMask |= (1 << outputId);
    } else {
        input->routeMask &= ~(1 << outputId);
    }
    return true;
}

// Every live input lets go of its pin's hardware (#652), before a LOAD or
// SYSTEM RESET wipes the whole table without going through clearInput().
void releaseAllInputPins() {
    for (uint8_t i = 0; i < MAX_INPUTS; i++)
        if (inputs[i].pin != 0xFF) releaseSensorPin(&inputs[i]);
}

bool clearInput(uint8_t pin) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    releaseSensorPin(input);   // an RPM/speed input's interrupt goes with it (#652)
    memset(input, 0, sizeof(Input));
    input->pin = 0xFF;

    // Recount active inputs
    numActiveInputs = 0;
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        if (inputs[i].pin != 0xFF && inputs[i].flags.isEnabled) {
            numActiveInputs++;
        }
    }

    return true;
}

// ===== CALIBRATION OVERRIDE FUNCTIONS =====
bool setInputCalibrationSteinhart(uint8_t pin, float bias, float a, float b, float c) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.useCustomCalibration = true;
    input->customCalibration.steinhart.bias_resistor = bias;
    input->customCalibration.steinhart.steinhart_a = a;
    input->customCalibration.steinhart.steinhart_b = b;
    input->customCalibration.steinhart.steinhart_c = c;

    return true;
}

bool setInputCalibrationLookup(uint8_t pin, float bias) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.useCustomCalibration = true;
    input->customCalibration.lookup.bias_resistor = bias;

    return true;
}

bool setInputCalibrationPressureLinear(uint8_t pin, float vMin, float vMax, float pMin, float pMax) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.useCustomCalibration = true;
    input->customCalibration.pressureLinear.voltage_min = vMin;
    input->customCalibration.pressureLinear.voltage_max = vMax;
    input->customCalibration.pressureLinear.output_min = pMin;
    input->customCalibration.pressureLinear.output_max = pMax;

    return true;
}

bool setInputCalibrationPressurePolynomial(uint8_t pin, float bias, float a, float b, float c) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.useCustomCalibration = true;
    input->customCalibration.pressurePolynomial.bias_resistor = bias;
    input->customCalibration.pressurePolynomial.poly_a = a;
    input->customCalibration.pressurePolynomial.poly_b = b;
    input->customCalibration.pressurePolynomial.poly_c = c;

    return true;
}

bool clearInputCalibration(uint8_t pin) {
    Input* input = getInputByPin(pin);
    if (input == nullptr) return false;

    input->flags.useCustomCalibration = false;
    memset(&input->customCalibration, 0, sizeof(CalibrationOverride));
    // Back to exactly what setInputSensor() installs (#460): the preset branch
    // of every driver checks the type, so a stale one fell through to the
    // driver's hard-coded default instead of the sensor's preset.
    const SensorInfo* flash = getSensorByIndex(input->sensorIndex);
    if (flash != nullptr) {
        SensorInfo info;
        loadSensorInfo(flash, &info);
        input->calibrationType = info.calibrationType;
        input->presetCalibration = info.defaultCalibration;
    }
    // A CAN import without its decode no longer reads the PID, so it no longer
    // is the PID's application either (#636); kept, it would fail the next
    // JSON IMPORT's quantity check once a reboot makes it TEMPERATURE again
    if (input->calibrationType == CAL_CAN_IMPORT) input->applicationIndex = 0;

    return true;
}

// ===== RUNTIME =====

void readAllInputs() {
    for (uint8_t i = 0; i < MAX_INPUTS; i++) {
        if (inputs[i].pin != 0xFF && inputs[i].flags.isEnabled && inputs[i].readFunction != nullptr) {
            readInputNow(inputs[i]);
        }
    }
}
