#!/usr/bin/env python3
"""SD logging on the ESP32-S3 while someone pulls the card (#335, #752).

    python3 tools/bench/esp32_sd_pull.py PORT [SECONDS] [--check]

Like sd_pull_watch.py, for a board that resets when its port is opened: this
holds the port. It resets the board, saves the configuration to the card and
loads it back, adds a RAM-only CSV-on-SD output (one row per 100 ms), goes to
RUN and prints "PULL THE CARD NOW" once rows are written. Then, for SECONDS
(default 60), every second: SYSTEM SD, how long it took to answer, and every
[SD]/error line or reset the board prints, with the time of day. Ends with
SYSTEM STATUS (longest loop pass) and SYSTEM DIAG HW. --check stops after a
few seconds of logging, for a run without a pull.

Wiring: an SPI microSD module on MOSI 11, MISO 13, SCK 12, CS 4 (a module with
a regulator needs 5 V on VCC). Build with
PLATFORMIO_BUILD_FLAGS='-D SPI_WIRED_BUS=0' if BUS SPI 0 isn't saved.
Never SAVEs to the board; writes sdbench.json and one LOG####.CSV to the card.
"""
import re, sys, time
import serial

args = [a for a in sys.argv[1:] if a != "--check"]
if not args:
    sys.exit(__doc__)
secs = 5 if "--check" in sys.argv else float(args[1]) if len(args) > 1 else 60
s = serial.Serial()
s.port, s.baudrate, s.timeout = args[0], 115200, 0.02
s.dtr = s.rts = False
s.open()
s.rts = True                         # reset, also where opening doesn't
time.sleep(0.1)
s.rts = False


def say(t):
    print(time.strftime("%H:%M:%S ") + t, flush=True)


def read(until, limit):
    """Text up to a match of `until`; prints notable lines as they pass."""
    out, t0 = "", time.time()
    while time.time() - t0 < limit and not re.search(until, out):
        out += s.read(4096).decode("utf-8", "replace")
    for l in out.splitlines():
        if re.search(r"\]\[SD\]|\[E\]|rst:0x|Last reset|Guru|abort|wdt", l):
            say("  " + l.strip())
    return out


def cmd(c, until=r"preOBD> ?$", limit=8):
    s.write((c + "\r\n").encode())
    return read(until, limit)


if "Watchdog 2000 ms" not in read(r"Watchdog 2000 ms", 25):
    sys.exit("the board did not boot into RUN")
time.sleep(0.5)
cmd("CONFIG", limit=3)
for c in ("SAVE sdbench.json", "LOAD sdbench.json"):
    say(c + ": " + " | ".join(l.strip() for l in cmd(c, limit=5).splitlines()
                              if re.search(r"ERROR|saved|loaded|success|applied", l, re.I)))
cmd("LOAD", limit=5)                 # back to the saved configuration
cmd("OUTPUT ADD CSV SD INTERVAL 100", limit=3)
cmd("RUN", limit=3)
time.sleep(3)
r = cmd("SYSTEM SD", r"SD: .*\n", 3)
say((re.search(r"SD: .*", r) or [r])[0].strip())
if "logging" not in r:
    sys.exit("not logging: nothing to pull")
if "--check" not in sys.argv:
    say("PULL THE CARD NOW")
t0 = time.time()
while time.time() - t0 < secs:
    t = time.time()
    r = cmd("SYSTEM SD", r"SD: \w+.*\n", 12)
    m = re.search(r"SD: \w+.*", r)
    took = time.time() - t
    say((m[0].strip() if m else "NO ANSWER") + (f"   (answer took {took:.1f} s)" if took > 0.5 else ""))
    time.sleep(max(0, 1 - took))
for c, pat in (("SYSTEM STATUS", r"Longest.*|Last reset.*"), ("SYSTEM DIAG HW", r".*SD .*")):
    for l in re.findall(pat, cmd(c, limit=10)):
        say(l.strip())
