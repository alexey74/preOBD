#!/usr/bin/env python3
"""#716 bench: a console port that hears its own output must not reset the board.

    python3 tools/bench/console_loopback.py <usb-port> [SERIALn]

Wiring: that port's TX jumpered to its RX. Default SERIAL8 on a Teensy 4.1
(RX 34, TX 35); Serial5 on a teensy40 is 21/20.

  1. CONFIG; note VERSION's "Last reset"
  2. BUS SERIAL <n> ENABLE, CONSOLE TRANSPORT SERIALn SECONDARY,
     OUTPUT ADD CSV SERIALn (the first bytes out of the port), RUN
  3. for 20 s, VERSION over USB every 2 s: each must answer, and the board
     must not reset (before #716 the watchdog reset it about 2 s into RUN)
  4. CONFIG, SYSTEM REBOOT (skipped if the board already reset): every
     change is RAM-only, so the reboot discards it. Never SAVEs.

PASS = every VERSION answered and "Last reset" never changed.
"""
import sys, time
import serial

if len(sys.argv) < 2:
    sys.exit(__doc__)
PORT = sys.argv[1]
TP = sys.argv[2].upper() if len(sys.argv) > 2 else "SERIAL8"
N = TP.replace("SERIAL", "")
fails = 0


def check(name, ok, detail=""):
    global fails
    print(("PASS " if ok else "FAIL ") + name)
    if not ok:
        fails += 1
        if detail:
            print("      " + detail.replace("\n", "\n      ")[-600:])


def open_port(wait=15):
    end = time.time() + wait
    while time.time() < end:
        try:
            s = serial.Serial(PORT, 115200, timeout=0.05)
            return s
        except (serial.SerialException, OSError):
            time.sleep(0.3)
    sys.exit("port did not come back: " + PORT)


s = open_port()


def read_for(sec, until=None):
    buf, end = b"", time.time() + sec
    while time.time() < end:
        try:
            buf += s.read(4096)
        except (serial.SerialException, OSError):
            return buf.decode(errors="replace") + "\n<port lost: the board reset>"
        if until and until in buf:
            break
    return buf.decode(errors="replace")


def cmd(c, sec=2):
    try:
        s.write((c + "\r\n").encode())
    except (serial.SerialException, OSError):
        return "<port lost: the board reset>"
    return read_for(sec, b"preOBD> ")


def last_reset(text):
    for line in text.splitlines():
        if "Last reset:" in line:
            return line.split("Last reset:", 1)[1].strip()
    return None


read_for(0.5)
cmd("")
cmd("CONFIG")
before = last_reset(cmd("VERSION"))
print(f"      last reset before: {before}")
check("VERSION answers at the start", before is not None)

r = cmd(f"BUS SERIAL {N} ENABLE") + cmd(f"CONSOLE TRANSPORT {TP} SECONDARY") + cmd(f"OUTPUT ADD CSV {TP}")
check(f"{TP} enabled as the console secondary with a CSV output", "ERROR" not in r, r)
cmd("RUN")

answered, total, lost = 0, 0, False
t0 = time.time()
while time.time() - t0 < 20:
    time.sleep(2)
    total += 1
    out = cmd("VERSION", 1.5)
    if "port lost" in out:
        lost = True
        break
    lr = last_reset(out)
    if lr is not None:
        answered += 1
        if lr != before:
            lost = True
            print(f"      last reset changed: {lr}")
            break
check(f"no reset for 20 s in RUN with {TP} looped", not lost)
check(f"USB answered VERSION {answered}/{total}", answered == total and total >= 9)

# Restore: RAM-only changes, discarded by a reboot (never SAVE). A board
# that already reset has lost them; wait for USB to come back instead.
s.close()
if not lost:
    s = open_port()
    cmd("CONFIG")
    cmd("SYSTEM REBOOT", 1)
    s.close()
time.sleep(5)
s = open_port()
read_for(4)
cmd("")
v = cmd("VERSION")
check("VERSION answers after the reboot", last_reset(v) is not None, v)
cs = cmd("CONSOLE STATUS")
check(f"test settings gone: console no longer on {TP}", TP not in cs, cs)
print("ALL PASS" if fails == 0 else f"{fails} FAILED")
sys.exit(1 if fails else 0)
