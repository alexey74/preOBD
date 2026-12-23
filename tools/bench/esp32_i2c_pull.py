#!/usr/bin/env python3
"""A BME280 on the ESP32-S3 while someone unplugs it and plugs it back (#721).

    python3 tools/bench/esp32_i2c_pull.py PORT [SECONDS] [--check] [--live]

Like esp32_sd_pull.py: opening the port resets the board, so this holds it. It
resets the board, adds the BME280's four readings and a CSV-on-USB output (one
row per 100 ms) in RAM only, goes to RUN and prints "UNPLUG IT NOW" once
values arrive. Then, for SECONDS (default 60), a line with the time of day when
the readings stop or come back, every 5 s in between, and for every BME280,
[Wire]/error line or reset the board prints. A pressure over 2 % off the first
one is WRONG: a chip that lost its settings converts its power-on defaults. "longest" is SYSTEM STATUS's
longest loop pass since RUN. Ends with SYSTEM STATUS and SYSTEM DIAG HW.
--check stops after a few seconds, for a run without a pull.

--live is for a board with native USB (Feather, Teensy): it is not reset, so
its I2C bus must be up already (an OLED counts) and the test's inputs and
output stay in RAM until you reboot it (CONFIG, SYSTEM REBOOT).

Wiring (S3): SDA 8, SCL 9, 3.3 V. The bus must start at boot: BUS I2C 0 saved, or a
throwaway build (see README.md).
Never SAVEs to the board.
"""
import re, sys, time
import serial

INPUTS = (("AMBIENT_TEMP", "BME280_TEMP", "AAT"),
          ("BAROMETRIC_PRESSURE", "BME280_PRESSURE", "BARO"),
          ("HUMIDITY", "BME280_HUMIDITY", "RH"),
          ("ELEVATION", "BME280_ELEVATION", "ELEV"))
args = [a for a in sys.argv[1:] if a not in ("--check", "--live")]
if not args:
    sys.exit(__doc__)
check, live = "--check" in sys.argv, "--live" in sys.argv
secs = 8 if check else float(args[1]) if len(args) > 1 else 60
s = serial.Serial()
s.port, s.baudrate, s.timeout = args[0], 115200, 0.02
if not live:
    s.dtr = s.rts = False
s.open()
if not live:
    s.rts = True                     # reset, also where opening doesn't
    time.sleep(0.1)
    s.rts = False
vals, seen, pend = {}, {}, ""
base, wrong = [], []                 # BARO: the first readings, and any over 2 % off


def say(t):
    print(time.strftime("%H:%M:%S ") + t, flush=True)


def take(text):
    """Keep CSV values; print notable lines. Whole lines only."""
    global pend
    *lines, pend = (pend + text).split("\n")
    for l in lines:
        m = re.match(r".*?\b(AAT|BARO|RH|ELEV),([^,]*),", l)
        if m:
            vals[m[1]], seen[m[1]] = m[2], time.time()
            if m[1] == "BARO" and re.fullmatch(r"-?[\d.]+", m[2]):
                p = float(m[2])
                base.append(p) if len(base) < 5 else None
                if abs(p - base[0]) > 0.02 * base[0]:
                    wrong.append(p)
                    if len(wrong) < 10 or len(wrong) % 50 == 0:
                        say(f"  WRONG: BARO {p}, was {base[0]} ({len(wrong)} so far)")
        elif re.search(r"BME280|\]\[I2C\]|\[E\]|\[W\]|Wire|ERROR|rst:0x|Guru|abort|wdt", l):
            say("  " + l.strip())


def read(until, limit):
    out, t0 = "", time.time()
    while time.time() - t0 < limit and not (until and re.search(until, out)):
        t = s.read(4096).decode("utf-8", "replace")
        out += t
        take(t)
    return out


def cmd(c, until=r"preOBD> ?$", limit=4):
    s.write((c + "\r\n").encode())
    return read(until, limit)


if not live and "Watchdog 2000 ms" not in read(r"Watchdog 2000 ms", 25):
    sys.exit("the board did not boot into RUN")
time.sleep(0.5)
cmd("CONFIG")
for app, sensor, _ in INPUTS:
    cmd(f"SET I2C {app} {sensor}")
cmd("OUTPUT ADD CSV USB INTERVAL 100")
cmd("RUN", limit=2)
read(None, 3)


def state():
    """What each reading shows now: a value, or a dash when none is current."""
    now, r = time.time(), []
    for _, _, a in INPUTS:
        v = vals.get(a, "")
        ok = now - seen.get(a, 0) < 1.6 and re.fullmatch(r"-?[\d.]+", v)
        r.append(f"{a} {v if ok else '-'}")
    return r


up = lambda st: sum(not x.endswith(" -") for x in st)
if up(state()) == 0:
    say("no readings: " + ", ".join(state()))
    print(cmd("SYSTEM DIAG HW"))
    sys.exit(1)
say("UNPLUG IT NOW" if not check else "reading")
t0, last, shown = time.time(), None, 0
while time.time() - t0 < secs:
    r = cmd("SYSTEM STATUS", r"Last reset: .*\n", 5)
    m = re.search(r"Longest loop pass: ([\d.]+ ms)", r)
    read(None, 0.5)
    st = state()
    if up(st) != last or time.time() - shown >= 5:
        say(f"{up(st)}/4  " + ", ".join(st) + f"   longest {m[1] if m else '?'}")
        last, shown = up(st), time.time()
say(f"wrong pressure readings: {len(wrong)}")
for c, pat in (("SYSTEM STATUS", r"Longest.*|Last reset.*"), ("SYSTEM DIAG HW", r".*(?:BME280|OLED).*")):
    for l in re.findall(pat, cmd(c)):
        say(l.strip())
