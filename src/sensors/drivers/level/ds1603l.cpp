#include "../../../buses/serial_manager.h"
#include "../../../core/log_tags.h"
#include "../../../core/message_api.h"
#include "../../../core/platform.h"
#include "../../../inputs/input.h"
#include "../../calibration_types.h"
#include <Arduino.h>
#include <cstdint>

#define DS1603L_NO_SENSOR_DETECTED 0    // Sensor not detected.
#define DS1603L_READING_SUCCESS 1       // Latest reading successful.
#define DS1603L_READING_CHECKSUM_FAIL 2 // Latest reading failed checksum.

// /**
//  * Initialize DS1603L
//  *
//  *
//  * @param ptr  Pointer to Input structure containing pin configuration
//  */
// void initDS1603LFuelLevel(Input *ptr) {
//   msg.debug.info(TAG_SENSOR, "init ds1603l rx on pin %d for %s", ptr->pin,
//                  ptr->abbrName);

// }

/**
 * Read fuel level as DS1603L distance
 * @param input Pointer to Input structure
 */
void readDS1603LFuelLevel(Input *input) {
  // Get calibration data from PROGMEM

  float V_min, V_max, output_min, output_max;
  const LinearCalibration *cal =
      (const LinearCalibration *)input->presetCalibration;
  V_min = pgm_read_float(&cal->voltage_min);
  V_max = pgm_read_float(&cal->voltage_max);
  output_min = pgm_read_float(&cal->output_min);
  output_max = pgm_read_float(&cal->output_max);

  uint8_t port_id = 2;
  // if (isSerialPortEnabled(&systemConfig.serial, port_id)) {
  //         uint32_t baudrate =
  //         getBaudRateFromIndex(systemConfig.serial.baudrate_index[port_id -
  //         1]);
  //         // initSerialPort(port_id, baudrate);

  Stream *sensorSerial = getSerialPort(port_id);
  // byte *buffer[4];
  // serial->readBytes(buffer, 4);
  uint8_t sensorStatus =
      DS1603L_NO_SENSOR_DETECTED; // The current status of the sensor.
  uint32_t serialData =
      0;               // A 4-byte buffer to store the latest transmission data.
  int16_t reading = 0; // The latest reading as returned by the sensor: water
                       // level in mm.
  uint32_t lastReadingTime = millis(); // When the last successful reading was
                                       // received, to detect disconnection.

  uint8_t bytes_read = 0;
  while (sensorSerial->available() &&
         bytes_read < 10) { // There is data in the buffer, process it.
    uint8_t serialByte = sensorSerial->read(); // Read a byte.
    bytes_read++;
    msg.debug.debug(TAG_SENSOR, "ds1603l: %02X", serialByte);
    serialData =
        (serialData << 8) |
        serialByte; // Use an unsigned long as convenient 4-byte rolling buffer.

    // Check whether we have a complete set of data: this should be the case if
    // the high byte = 255. The sensor returns four bytes at a time, which are
    // stored in the serialData variable. Every time a new byte arrives this
    // buffer serialData is left shifted, old bytes just drop out, and only the
    // latest four are kept. A complete transmission now looks like this in
    // serialData: Byte 3: Start byte (255). Byte 2: Data_H (reading in mm, high
    // byte). Byte 1: Data_L (reading in mm, low byte). Byte 0: Checksum.
    //
    // In the calculation of checksum we don't have to worry about higher bits,
    // only the low 8 bits are actually used thanks to checksum being declared
    // as 8-bit integer.
    //
    if (serialData >> 24 == 255) {    // Byte 3 is a start byte.
      uint8_t checksum = 255;         // Header
      checksum += (serialData >> 16); // + data_H
      checksum += (serialData >> 8);  // + data_L
      if (checksum ==
          (serialData & 0xFF)) { // Check whether the checksum is correct.
        reading = serialData >> 8 & 0xFFFF; // Byte 2 = data_H, byte 1 = data_L.
                                            // Together they're the level in mm.
        msg.debug.debug(TAG_SENSOR, "ds1603l: %dmm", reading);

        sensorStatus = DS1603L_READING_SUCCESS; // Successful reading!
        lastReadingTime =
            millis(); // Check when we had the latest successful reading. Sensor
                      // should transmit every 1-2 seconds.
      } else {
        sensorStatus =
            DS1603L_READING_CHECKSUM_FAIL; // Failed the checksum; returning
                                           // previous reading.
      }
    }
  }
  if (millis() - lastReadingTime >
      10000) { // Sensor should transmit every 1-2 seconds.
    sensorStatus = DS1603L_NO_SENSOR_DETECTED; // Sensor disconnected or so?
  }
  if (sensorStatus == DS1603L_READING_SUCCESS) {
    // Inside tolerance band but slightly outside spec: clamp to range.

    if (reading < V_min)
      reading = V_min;
    if (reading > V_max)
      reading = V_max;
    // Linear interpolation: Y = (V - V_min) / (V_max - V_min) * (Y_max -
    // Y_min) + Y_min
    input->value =
        ((reading - V_min) / (V_max - V_min)) * (output_max - output_min) +
        output_min;

  } else {
    input->value = NAN;
  }
}