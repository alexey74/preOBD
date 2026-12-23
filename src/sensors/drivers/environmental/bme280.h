/*
 * bme280.h - What the BME280 driver knows about its chip, for diagnostics.
 *
 * The read functions only say NAN; SYSTEM DIAG INPUTS asks here why (#746).
 * Read-only: asking changes nothing on the bus.
 */
#ifndef BME280_H
#define BME280_H

#include <stdint.h>

enum Bme280Status : uint8_t {
    BME_ST_NOT_STARTED,  // no BME280 input has been set up yet
    BME_ST_NO_BUS,       // set up with no I2C bus selected
    BME_ST_NOT_FOUND,    // nothing answered at 0x76 or 0x77 when set up
    BME_ST_LOST,         // found, then stopped answering (#589)
    BME_ST_OK,           // found and answering
    BME_ST_NOT_BUILT     // BME280 support is not in this build
};

Bme280Status bme280Status();
uint8_t bme280Address();   // 0x76 or 0x77 once found, else 0

#endif // BME280_H
