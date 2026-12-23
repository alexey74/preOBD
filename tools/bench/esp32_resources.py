#!/usr/bin/env python3
"""Heap, loop stack and longest loop pass on the ESP32-S3 (#741, #721 item 6).

    on the Pi:   python3 esp32_resources.py PORT [SECONDS] [--ble] [--cmd "OUTPUT ADD ..."]...

Opens the console UART (which resets the board), then: figures after boot, after
SECONDS (default 20) in RUN, and after a SYSTEM DUMP JSON. With --ble it also
puts the console secondary on ESP32_BT (RAM only), prints "READY FOR BLE", waits
for SECONDS more in RUN and reads the figures again; start
tools/bench/esp32_load.py on the Mac when it says so. Each --cmd runs in CONFIG
before that loaded stretch (RAM only), e.g. to add outputs. Ends with a reboot, and
checks that the configuration dump is what it was at the start.

Wiring: none beyond the console UART. Never SAVEs.
"""
import json, re, sys, time
import serial

args, extra, rest = [], [], iter(sys.argv[1:])
for a in rest:
    if a == "--cmd":
        extra.append(next(rest))
    elif a != "--ble":
        args.append(a)
port, secs = args[0], float(args[1]) if len(args) > 1 else 20
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.05
s.dtr = s.rts = False
s.open()


def read(quiet, limit):
    out, t0, last = b"", time.time(), time.time()
    while time.time() - t0 < limit and time.time() - last < quiet:
        d = s.read(8192)
        if d:
            out, last = out + d, time.time()
    return out.decode("utf-8", "replace")


def cmd(c, quiet=0.4, limit=15):
    s.reset_input_buffer()
    s.write((c + "\r\n").encode())
    return read(quiet, limit)


def figures(label):
    # The time limit is for a CSV output on this port, which never goes quiet
    st, v = cmd("SYSTEM STATUS", limit=2), cmd("VERSION", limit=2)
    for pat, text in ((r"Longest loop pass:.*", st), (r"RAM:.*", v), (r"Last reset:.*", v)):
        m = re.search(pat, text)
        print(f"{label:10} {m.group(0).strip() if m else 'MISSING ' + pat}", flush=True)


def dump():
    t = cmd("SYSTEM DUMP JSON", 1.0)
    d = json.loads(t[t.index("{"):t.rindex("}") + 1])
    d.pop("timestamp", None)
    d["firmware"].pop("timestamp", None)     # seconds since boot
    return d


def boot():
    t = read(3.0, 12)
    if "Initialization complete" not in t:
        sys.exit("the board did not boot:\n" + t[-600:])


boot()
before = dump()
cmd("CONFIG"); cmd("RUN")
figures("boot")
cmd("CONFIG"); cmd("RUN")
time.sleep(secs)
figures("RUN idle")
dump()
figures("+dump")
if "--ble" in sys.argv or extra:
    cmd("CONFIG")
    if "--ble" in sys.argv:
        extra.append("CONSOLE TRANSPORT ESP32_BT SECONDARY")
    for c in extra:
        print(cmd(c).strip(), flush=True)
    cmd("RUN")
    print("READY FOR BLE", flush=True)
    time.sleep(secs)
    figures("RUN loaded")
cmd("CONFIG", limit=2)
s.write(b"SYSTEM REBOOT\r\n")
boot()
print("config unchanged:", dump() == before)
