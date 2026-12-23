#!/usr/bin/env python3
"""An I2C LCD on the ESP32-S3 while someone unplugs it and plugs it back (#721).

    python3 tools/bench/esp32_lcd_pull.py PORT [--check] [--pulls N] [--max SECONDS]

Opening the port resets the board, so this holds it. It resets the board, turns
the alarm output off in RAM (no buzzer), goes to RUN, then twice a second asks
SYSTEM DIAG HW (does the address answer on the bus) and SYSTEM STATUS (longest
loop pass since RUN). It prints a line with the time of day on every change, and
any reset or I2C error. Setting the panel up again takes over 50 ms, so the
longest pass shows it happened. Stops 8 s after the Nth return (default 2; the
driver retries every 5 s), or after --max seconds (default 600), then asks
DISPLAY STATUS (CONFIG only) for the driver's view. --check: no pull.

Wiring (S3): SDA 8, SCL 9. A 5 V backpack must be powered from 3.3 V or go
through a level shifter: its pull-ups would put 5 V on the S3's pins.
The LCD must be up at boot: DISPLAY TYPE LCD and the I2C bus saved, or a
throwaway build that sets systemConfig.displayType after initSystemConfig(),
with -D I2C_WIRED_BUS=0. Never SAVEs to the board.
"""
import argparse, re, sys, time
import serial

ap = argparse.ArgumentParser()
ap.add_argument("port")
ap.add_argument("--check", action="store_true")
ap.add_argument("--pulls", type=int, default=2)
ap.add_argument("--max", type=float, default=600)
a = ap.parse_args()

s = serial.Serial()
s.port, s.baudrate, s.timeout = a.port, 115200, 0.02
s.dtr = s.rts = False
s.open()
s.rts = True
time.sleep(0.1)
s.rts = False


def say(t):
    print(time.strftime("%H:%M:%S ") + t, flush=True)


def read(until, limit):
    out, t0 = "", time.time()
    while time.time() - t0 < limit and not re.search(until, out):
        out += s.read(4096).decode("utf-8", "replace")
    for l in out.splitlines():
        if re.search(r"rst:0x|Guru|abort\(|task_wdt|\[E\]|i2c.*(?:rror|imeout)|\[DISPLAY\]", l):
            say("  " + l.strip())
    return out


def cmd(c, until=r"preOBD> ?$", limit=4):
    s.write((c + "\r\n").encode())
    return read(until, limit)


def state():
    h = cmd("SYSTEM DIAG HW")
    t = cmd("SYSTEM STATUS")
    bus = re.search(r"LCD \(I2C (0x\w+)\) \.+ (.*)", h)
    loop = re.search(r"Longest loop pass: ([\d.]+) ms", t)
    return (bus[2].strip() if bus else "?"), (bus[1] if bus else "?"), (loop[1] if loop else "?")


def finish():
    say("end: " + LINE % state())
    for l in re.findall(r"Last reset.*", cmd("SYSTEM STATUS")):
        say(l.strip())
    cmd("CONFIG")
    print(cmd("DISPLAY STATUS"))


LINE = "LCD: %s at %s | longest pass %s ms"
if "Watchdog 2000 ms" not in read(r"Watchdog 2000 ms", 25):
    sys.exit("the board did not boot into RUN")
time.sleep(0.3)
cmd("CONFIG")
cmd("ALARM DISABLE")
cmd("RUN", limit=2)
time.sleep(1)
first = state()
if first[0] != "OK":
    sys.exit(f"the LCD doesn't answer before the test: {first}")
say(LINE % first)
if a.check:
    finish()
    sys.exit()
say("UNPLUG IT WHEN READY, wait about 10 s, plug it back")
last, t0, pulls, lost, back_at = first, time.time(), 0, None, None
while time.time() - t0 < a.max:
    st = state()
    if st[0] != last[0] or st[2] != last[2]:
        say(LINE % st)
        if st[0] != "OK" and lost is None:
            lost = time.time()
        elif st[0] == "OK" and lost:
            pulls += 1
            say(f"BACK after {time.time() - lost:.0f} s (pull {pulls} of {a.pulls})")
            lost, back_at = None, time.time()
        last = st
    if pulls >= a.pulls and not lost and time.time() - back_at > 8:
        break
    time.sleep(0.4)
finish()
