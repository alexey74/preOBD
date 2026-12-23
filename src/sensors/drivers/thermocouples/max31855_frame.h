/*
 * max31855_frame.h - the MAX31855's 32-bit reply, decoded (native-tested)
 */
#ifndef MAX31855_FRAME_H
#define MAX31855_FRAME_H

#include <math.h>
#include <stdint.h>

// Bits 31-18: probe temperature, signed, 0.25 °C. Bits 15-4: the chip's own,
// 0.0625 °C. Bits 2-0: short to VCC, short to GND, open.
// NAN on a fault, and on a reply no chip sent (#767): all ones has the fault
// bits set, and all zeros would put probe and chip both at exactly 0 °C.
inline float max31855Celsius(uint32_t frame) {
    if (frame == 0 || (frame & 0x07)) return NAN;
    int16_t quarters = (int16_t)(frame >> 18);           // 14 bits
    if (quarters & 0x2000) quarters |= (int16_t)0xC000;  // sign
    return quarters * 0.25f;
}

#endif // MAX31855_FRAME_H
