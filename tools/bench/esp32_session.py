#!/usr/bin/env python3
"""Persistent console session on an ESP32-S3-DevKitC-1 UART port, for interactive
bench work where RAM-only changes must survive between commands.

Opening the CP2102N port on the bench Pi resets the board every time, so a
one-shot script per command loses any RAM-only config. This holds the port
open once and relays: it reads command lines from a FIFO and appends everything
the board prints to a log file.

  on the Pi:   python3 esp32_session.py PORT FIFO LOG      (run in background)
  send:        echo 'SYSTEM STATUS' > FIFO
  read:        tail LOG

Wiring needed: none beyond the console UART. Never SAVEs: it sends only what
you write to the FIFO. Send the word __quit__ to the FIFO to stop it.
"""
import os, sys, time, threading
import serial

port, fifo, log = sys.argv[1:4]
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.1
s.dtr = False
s.rts = False
s.open()
if not os.path.exists(fifo):
    os.mkfifo(fifo)
lf = open(log, "ab", buffering=0)
stop = False
T0 = time.time()


def reader():
    # Every line is stamped with seconds since the session opened, so loop
    # cadence (CSV lines) and command latency can be read from the log.
    buf = b""
    while not stop:
        d = s.read(8192)
        if not d:
            continue
        buf += d
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            lf.write(b"[%9.3f] " % (time.time() - T0) + ln.rstrip(b"\r") + b"\n")
        if buf.endswith(b"> "):          # the prompt has no newline
            lf.write(b"[%9.3f] %s\n" % (time.time() - T0, buf))
            buf = b""


threading.Thread(target=reader, daemon=True).start()
while True:
    with open(fifo) as f:          # blocks until a writer opens it
        for line in f:
            line = line.rstrip("\n")
            if line == "__quit__":
                stop = True
                sys.exit(0)
            lf.write(b"[%9.3f] >>>> %s\n" % (time.time() - T0, line.encode()))
            s.write((line + "\r\n").encode())
