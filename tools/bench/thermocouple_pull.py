#!/usr/bin/env python3
"""What a thermocouple input says while someone breaks its wiring (#767).

    python3 tools/bench/thermocouple_pull.py PORT CS_PIN SENSOR [SECONDS]   (CS_PIN as LIST INPUTS shows it)

    python3 tools/bench/thermocouple_pull.py /dev/cu.usbmodemX 10 MAX31855 300

Adds SENSOR (MAX31855 or MAX6675) on CS_PIN in RAM only, in CONFIG mode, then
asks SYSTEM DIAG INPUTS three times a second and prints a line with the time of
day when the verdict changes, and every 20 s. SECONDS defaults to 5.
The SPI bus must be running: a sensor or SD card saved, or a throwaway build
with -D SPI_WIRED_BUS=0 and busNeeds |= BUS_NEED_SPI in main.cpp.
Reboot the board afterwards to drop the test input. Never SAVEs.
Not for the ESP32-S3's UART port, which resets the board on open.
"""
import re, sys, time
import serial

if len(sys.argv) < 4:
    sys.exit(__doc__)
port, pin, sensor = sys.argv[1:4]
secs = float(sys.argv[4]) if len(sys.argv) > 4 else 5
s = serial.Serial(port, 115200, timeout=0.02)


def cmd(c, wait=0.3):
    s.reset_input_buffer()
    s.write((c + "\r\n").encode())
    time.sleep(wait)
    return s.read(s.in_waiting or 1).decode(errors="replace")


for c in ("CONFIG", f"SET {pin} EGT {sensor}"):
    r = cmd(c, 1)
if "configured" not in r:
    sys.exit(r)
last, shown, t0 = None, 0, time.time()
while time.time() - t0 < secs:
    m = re.search(rf"EGT\s+pin {pin}\s+(.*)", cmd("SYSTEM DIAG INPUTS"))
    if not m:
        continue
    line = m[1].strip()
    verdict = "ZERO" if "(0.0 degC)" in line else line.split("  ")[0]
    if verdict != last or time.time() - shown > 20:
        print(time.strftime("%H:%M:%S ") + line, flush=True)
        last, shown = verdict, time.time()
