/*
 * bme280.cpp - Bosch BME280 Environmental Sensor
 *
 * Implements I2C communication with BME280 combined humidity, pressure,
 * and temperature sensor. Provides temperature, pressure, humidity, and
 * calculated elevation readings.
 *
 * Note: This file includes conditional compilation guards to allow building
 * without BME280 library when not needed.
 */

#include "../../../config.h"
#include "../../../core/platform.h"
#include "../../../buses/bus_manager.h"
#include "../../../inputs/input.h"
#include "../../../core/message_api.h"
#include "../../../core/log_tags.h"
#include "../../../config/system_config.h"   // seaLevelPressureHpa() (SYSTEM SEA_LEVEL)
#include <Wire.h>
#include "bme280.h"

#if INCLUDE_BME280
#include <Adafruit_BME280.h>

// Shared BME280 object and state (lazy initialization)
static Adafruit_BME280* bme280_ptr = nullptr;
static bool bme280_initialized = false;
static uint8_t bme280_i2c_address = 0x00;  // 0 = not yet detected

// Recovery after the chip stops answering (#589) or loses power (#757). A
// chip that has just powered up answers, but sleeps with its data registers at
// their defaults, which the library converts into plausible wrong values
// (0.67 bar, 3,300 m). So its ctrl_meas register must still hold what
// setSampling() wrote before a read is trusted; if not, the settings are
// re-applied and reads are NAN until the first measurement is done (113 ms at
// most with x16 oversampling, datasheet 9.1).
static const uint8_t BME280_CTRL_MEAS = 0xB7;   // setSampling()'s defaults: T x16, P x16, normal mode
static const uint32_t BME280_SETTLE_MS = 150;
static bool bme280_settling = false;      // settings re-applied, no measurement yet
static uint32_t bme280_setup_at = 0;
static bool bme280_lost = false;          // stopped answering
static Bme280Status bme280_setup_result = BME_ST_NOT_STARTED;   // for diagnostics (#746)

// ===== INITIALIZATION =====

/**
 * Initialize BME280 sensor
 *
 * Performs lazy initialization of BME280 via I2C.
 * Auto-detects I2C address (tries 0x76 first, then 0x77).
 *
 * @param ptr  Pointer to Input structure (not used, but required for init signature)
 *
 * @note Only initializes once - subsequent calls return immediately
 * @note If initialization fails, all read functions will return NAN
 */
void initBME280(Input* ptr) {
    // If already initialized, nothing to do
    if (bme280_initialized) {
        return;
    }

    // Create BME280 object on first use
    if (!bme280_ptr) {
        bme280_ptr = new Adafruit_BME280();
    }

    // Auto-detect I2C address (try 0x76 first, then 0x77)
    // Use the active I2C bus from bus_manager
    TwoWire* i2c = getActiveI2C();
    if (!i2c) {
        msg.debug.error(TAG_SENSOR, "I2C not configured — run 'BUS I2C 0' then SAVE and reboot");
        bme280_setup_result = BME_ST_NO_BUS;
        delete bme280_ptr;
        bme280_ptr = nullptr;
        return;
    }
    if (bme280_ptr->begin(0x76, i2c)) {
        bme280_initialized = true;
        bme280_i2c_address = 0x76;
    } else if (bme280_ptr->begin(0x77, i2c)) {
        bme280_initialized = true;
        bme280_i2c_address = 0x77;
    }

    bme280_setup_result = bme280_initialized ? BME_ST_OK : BME_ST_NOT_FOUND;
    if (bme280_initialized) {
        // Show virtual pin number (I2C:0, I2C:1, etc.)
        if (ptr->pin >= 0xF0) {
            msg.debug.info(TAG_SENSOR, "BME280 (0x%02X) initialized on I2C:%d for %s",
                          bme280_i2c_address, ptr->pin - 0xF0, ptr->abbrName);
        } else {
            msg.debug.info(TAG_SENSOR, "BME280 (0x%02X) initialized for %s",
                          bme280_i2c_address, ptr->abbrName);
        }
    } else {
        msg.debug.warn(TAG_SENSOR, "BME280 not found at 0x76 or 0x77");
        msg.debug.warn(TAG_SENSOR, "BME280 sensors will read NAN");
        delete bme280_ptr;
        bme280_ptr = nullptr;
    }
}

// Whether the chip still has the settings setSampling() gave it.
static bool bme280Configured(TwoWire* i2c) {
    i2c->beginTransmission(bme280_i2c_address);
    i2c->write((uint8_t)BME280_REGISTER_CONTROL);
    if (i2c->endTransmission() != 0) return false;
    if (i2c->requestFrom(bme280_i2c_address, (uint8_t)1) != 1) return false;
    return i2c->read() == BME280_CTRL_MEAS;
}

// Whether a read can trust the chip right now. The Adafruit library never
// checks its I2C transfers: a missing chip's reads compute from leftover
// buffer bytes into plausible wrong values (RH 100 %, baro -0.2 bar, #589).
// So probe the address first (zero bytes: fast, and harmless when NACKed).
//
// Recovery re-applies the settings with setSampling() (the defaults begin()
// uses: four register writes) rather than calling begin() again. begin()
// would re-run Wire.begin() (resetting the shared bus clock), block ~120 ms,
// and can spin forever in its calibration-wait loop if the chip drops
// mid-init. The calibration it reads lives in the chip's own NVM, so it
// still holds for the same chip.
static bool bme280Ready() {
    if (!bme280_ptr || !bme280_initialized) return false;
    TwoWire* i2c = getActiveI2C();
    if (!i2c) return false;
    i2c->beginTransmission(bme280_i2c_address);
    if (i2c->endTransmission() != 0) {
        if (!bme280_lost) {
            bme280_lost = true;
#if !defined(__AVR__)   // msg.debug format strings sit in RAM on AVR
            msg.debug.warn(TAG_SENSOR, "BME280 not answering, reading NAN");
#endif
        }
        return false;
    }
    if (!bme280Configured(i2c)) {
#if !defined(__AVR__)
        if (!bme280_lost && !bme280_settling)
            msg.debug.warn(TAG_SENSOR, "BME280 lost its settings (power dip?), setting it up again");
#endif
        bme280_ptr->setSampling();
        bme280_setup_at = millis();
        bme280_settling = true;
        return false;
    }
    if (bme280_settling) {
        if ((uint32_t)(millis() - bme280_setup_at) < BME280_SETTLE_MS) return false;
        bme280_settling = false;
    }
    if (bme280_lost) {
        bme280_lost = false;
#if !defined(__AVR__)
        msg.debug.info(TAG_SENSOR, "BME280 back");
#endif
    }
    return true;
}

// ===== READING FUNCTIONS =====

/**
 * Read BME280 temperature
 *
 * @param ptr  Pointer to Input structure to store temperature reading
 * @return     Temperature in Celsius, or NAN if sensor not initialized
 */
void readBME280Temp(Input *ptr) {
    if (bme280Ready()) {
        ptr->value = bme280_ptr->readTemperature();  // Store in Celsius
    } else {
        ptr->value = NAN;
    }
}

/**
 * Read BME280 pressure
 *
 * @param ptr  Pointer to Input structure to store pressure reading
 * @return     Pressure in bar, or NAN if sensor not initialized
 */
void readBME280Pressure(Input *ptr) {
    if (bme280Ready()) {
        ptr->value = bme280_ptr->readPressure() / 100000.0;  // Store in bar
    } else {
        ptr->value = NAN;
    }
}

/**
 * Read BME280 humidity
 *
 * @param ptr  Pointer to Input structure to store humidity reading
 * @return     Relative humidity in percent (0-100), or NAN if sensor not initialized
 */
void readBME280Humidity(Input *ptr) {
    if (bme280Ready()) {
        ptr->value = bme280_ptr->readHumidity();  // Store as percentage (0-100)
    } else {
        ptr->value = NAN;
    }
}

/**
 * Read BME280 calculated elevation
 *
 * Calculates elevation based on atmospheric pressure, against the
 * SYSTEM SEA_LEVEL reference.
 *
 * @param ptr  Pointer to Input structure to store elevation reading
 * @return     Elevation in meters, or NAN if sensor not initialized
 */
void readBME280Elevation(Input *ptr) {
    if (bme280Ready()) {
        ptr->value = bme280_ptr->readAltitude(seaLevelPressureHpa());  // Store in meters
    } else {
        ptr->value = NAN;
    }
}

// ===== DIAGNOSTICS (#746) =====

Bme280Status bme280Status() {
    if (bme280_initialized) return bme280_lost ? BME_ST_LOST : BME_ST_OK;
    return bme280_setup_result;
}

uint8_t bme280Address() {
    return bme280_initialized ? bme280_i2c_address : 0;
}

#else

// ===== STUB IMPLEMENTATIONS (BME280 DISABLED) =====

Bme280Status bme280Status() { return BME_ST_NOT_BUILT; }
uint8_t bme280Address() { return 0; }

void initBME280(Input* ptr) {
    msg.debug.warn(TAG_SENSOR, "BME280 support not compiled in");
}

void readBME280Temp(Input *ptr) { ptr->value = NAN; }
void readBME280Pressure(Input *ptr) { ptr->value = NAN; }
void readBME280Humidity(Input *ptr) { ptr->value = NAN; }
void readBME280Elevation(Input *ptr) { ptr->value = NAN; }

#endif // INCLUDE_BME280
