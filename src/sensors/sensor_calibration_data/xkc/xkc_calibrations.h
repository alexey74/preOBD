/*
 * xkc_calibrations.h - XKC Sensor Calibration Data
 *
 * Contains calibrations for XKC sensors.
 * Add description of sensor types covered.
 */

#ifndef XKC_CALIBRATIONS
#define XKC_CALIBRATIONS

#include <Arduino.h>
// #include "../../calibration_types.h"
#include "../../../config.h"

// ===== XKC SENSOR CALIBRATIONS =====

// Add your calibrations here
static const PROGMEM LinearCalibration xkc_ds1603l_cal = {
    .voltage_min = 0,
    .voltage_max = 254.0, // 10 inch
    .output_min = 0.0,
    .output_max = 100.0
};

#endif // XKC_CALIBRATIONS