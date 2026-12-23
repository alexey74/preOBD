/*
 * diag_classify.h - How SYSTEM DIAG INPUTS probes an input, by its sensor.
 *
 * Split out of cmd_system.cpp so the native tests can run it against every
 * sensor in the library (#746).
 */
#ifndef DIAG_CLASSIFY_H
#define DIAG_CLASSIFY_H

#include <stdint.h>
#include "../sensors/calibration_types.h"

// Diagnostic class — how a given input is electrically probed.
enum DiagClass : uint8_t {
    DC_RESISTIVE,    // divider sense: raw ADC -> ohms (thermistor / resistive pressure / level)
    DC_VOLTAGE,      // direct/divider voltage at the pin
    DC_FREQUENCY,    // edge-counted (RPM / speed) — passive for now
    DC_CAN,          // CAN-imported frame — passive for now
    DC_THERMOCOUPLE, // SPI amp; runtime read already returns NaN on open-circuit bit
    DC_I2C,          // reads over the I2C bus, not a pin (BME280) — passive (#746)
    DC_OTHER         // digital switches, anything else — passive
};

// The sensor decides the I2C and thermocouple classes; the input's own
// calibration type (it may carry a custom one) decides the rest.
DiagClass diagClassifySensor(uint8_t sensorIndex, CalibrationType cal, MeasurementType m);

// True when the input's sensor is one of the BME280 entries, so the BME280
// driver can say why it reads NaN.
bool diagSensorIsBme280(uint8_t sensorIndex);

#endif // DIAG_CLASSIFY_H
