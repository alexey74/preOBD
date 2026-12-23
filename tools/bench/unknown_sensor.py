#!/usr/bin/env python3
"""#732 bench: an input whose saved sensor this build doesn't have.

    python3 tools/bench/unknown_sensor.py <usb-port> <pin> [rule-id]

Needs a bench-only image in which the sensor saved on <pin> is missing, e.g.
the sensor's nameHash changed by one in src/sensors/sensor_library/sensors/
(build, copy the hex, revert: never commit it). Flash that, run this, then
flash the normal image back: nothing here writes EEPROM.

  1. CONFIG, LOAD: the load names the pin and the unknown sensor hash
  2. RUN, 10 s: LIST INPUTS shows "---" for <pin>, INFO says "(no sensor)",
     RULE LIST shows val=--- and the rule is not ACTIVE

Never SAVEs.
"""
import sys, time
import serial

if len(sys.argv) < 3:
    sys.exit(__doc__)
PORT, PIN = sys.argv[1], sys.argv[2].upper()
RULE = sys.argv[3] if len(sys.argv) > 3 else None
s = serial.Serial(PORT, 115200, timeout=0.05)
fails = 0


def check(name, ok, detail=""):
    global fails
    print(("PASS " if ok else "FAIL ") + name)
    if not ok:
        fails += 1
        if detail:
            print("      " + detail.strip().replace("\n", "\n      ")[-800:])


def cmd(c, sec=2):
    s.reset_input_buffer()
    s.write((c + "\r\n").encode())
    buf, end = b"", time.time() + sec
    while time.time() < end:
        buf += s.read(4096)
    return buf.decode(errors="replace")


cmd("", 1)
cmd("CONFIG", 1)
r = cmd("LOAD", 3)
check(f"LOAD names {PIN}'s unknown sensor", f"Input {PIN}: its saved sensor (hash 0x" in r, r)
cmd("RUN", 1)
time.sleep(10)

li = cmd("LIST INPUTS")
line = next((l for l in li.splitlines() if l.strip().startswith(PIN + ":")), "")
check(f"LIST INPUTS: {PIN} = ---", line.rstrip().endswith("= ---") or "= --- " in line, li)
info = cmd(f"INFO {PIN}")
check(f"INFO {PIN}: Current Value: --- (no sensor)", "Current Value: --- (no sensor)" in info, info)
rl = cmd("RULE LIST")
if RULE is not None:
    row = next((l for l in rl.splitlines() if l.strip().startswith(f"#{RULE} ")), "")
    check(f"rule #{RULE}: val=---", "val=---" in row, rl)
    check(f"rule #{RULE}: not ACTIVE on the 0 it never read", row and " ACTIVE " not in row, rl)
print(rl)
print("ALL PASS" if fails == 0 else f"{fails} FAILED")
sys.exit(1 if fails else 0)
