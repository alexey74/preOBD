#!/usr/bin/env python3
"""ota_usb.py - stage and install a firmware update over the USB console
(SYSTEM UPDATE DATA, OTA_PLAN.md §6, D5). Standard library only, so it runs on
the bench Pi as is.

    ota_usb.py PORT send  .pio/build/feather_f405_ota/firmware.ota
    ota_usb.py PORT status
    ota_usb.py PORT install          # CONFIG + SYSTEM UPDATE INSTALL CONFIRM
    ota_usb.py PORT update FILE      # send, wait for the backup, install, wait, status
    ota_usb.py PORT cmd "VERSION"    # any command, print the reply

firmware.ota is the build's own (scripts/ota_image.py writes it beside
firmware.bin). `send` follows the board's "next=" offsets, so it resumes a
transfer cut by a reset. Never SAVEs anything.
"""
import base64
import os
import re
import select
import sys
import termios
import time

CHUNK = 64            # 88 base64 chars: the line stays under the 127-char CLI limit
# The whole line: a partial "next=6" must not be read as offset 6.
REPLY = re.compile(rb"UPDATE (OK|WAIT|ERROR)(?: ([A-Z_]+))?(?: next=(\d+))?\r?\n")


class Port:
    def __init__(self, path):
        self.path = path
        self.fd = None
        self.open()

    def open(self, wait=20.0):
        end = time.time() + wait
        while True:
            try:
                self.fd = os.open(self.path, os.O_RDWR | os.O_NOCTTY)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.5)
        a = termios.tcgetattr(self.fd)
        a[0] = a[1] = a[3] = 0
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = b""

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def read(self, t, first=False):
        """Read for `t` seconds; with `first`, return as soon as data arrives.
        False if the port went away."""
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], max(0.0, end - time.time()))
            if r:
                try:
                    d = os.read(self.fd, 4096)
                except OSError:
                    return False
                if not d:
                    return False
                self.buf += d
                if first:
                    return True
        return True

    def write(self, line):
        os.write(self.fd, line.encode() + b"\r\n")

    def cmd(self, line, wait=1.5):
        self.buf = b""
        self.read(0.05)
        self.buf = b""
        self.write(line)
        self.read(wait)
        return self.buf.decode(errors="replace")

    def until(self, pattern, timeout):
        """Read until `pattern` (bytes regex) matches the buffer; the match or None."""
        end = time.time() + timeout
        while time.time() < end:
            m = pattern.search(self.buf)
            if m:
                return m
            if not self.read(min(0.5, max(0.0, end - time.time())), first=True):
                return None
        return pattern.search(self.buf)


def wait_checked(port, timeout=30):
    """After the last byte the board checks the image in the background:
    poll STATUS until it is staged, or the transfer failed."""
    end = time.time() + timeout
    while time.time() < end:
        out = port.cmd("SYSTEM UPDATE STATUS", 1.0)
        if re.search(r"State: (STAGED|BACKUP_READY)", out):
            return True
        m = re.search(r"Last transfer error: (\S+)", out)
        if m and "Receiving:" not in out:
            print("ERROR %s after the last byte" % m.group(1))
            return False
        time.sleep(0.3)
    print("FAIL: not staged within %d s" % timeout)
    return False


def send(port, path):
    data = open(path, "rb").read()
    t0 = time.time()
    off, lines, last_print, waits = 0, 0, 0, 0
    while True:
        chunk = data[off:off + CHUNK]
        if not chunk:
            ok = wait_checked(port)
            dt = time.time() - t0
            if ok:
                print("DONE: %d B in %.1f s (%d lines, %d waits, %.1f KB/s), checked and staged"
                      % (len(data), dt, lines, waits, len(data) / 1024 / dt))
            return ok
        port.buf = b""
        port.write("SYSTEM UPDATE DATA %d %s" % (off, base64.b64encode(chunk).decode()))
        m = port.until(REPLY, 15)
        lines += 1
        if not m:
            print("FAIL: no reply at offset %d: %r" % (off, port.buf[-200:]))
            return False
        kind, reason, nxt = m.group(1), m.group(2), m.group(3)
        if kind == b"WAIT":              # erasing ahead: send the same offset again
            waits += 1
            time.sleep(0.02)
            off = int(nxt)
            continue
        if kind == b"ERROR":
            print("ERROR %s at offset %d (next=%s)" % (reason.decode() if reason else "?", off,
                                                      nxt.decode() if nxt else "?"))
            return False
        n = int(nxt)
        if n != off + len(chunk):
            print("  resuming at %d (sent %d)" % (n, off))
        off = n
        if off - last_print >= 64 * 1024:
            last_print = off
            print("  %d / %d B, %.0f s" % (off, len(data), time.time() - t0))


def status(port):
    out = port.cmd("SYSTEM UPDATE STATUS", 2.0)
    print(out.strip())
    return out


def install(port):
    print(port.cmd("CONFIG", 1.0).strip())
    out = port.cmd("SYSTEM UPDATE INSTALL CONFIRM", 3.0)
    print(out.strip())
    return "Installing" in out


def wait_back(port, timeout=90):
    """The board resets: wait for the port to come back and answer VERSION."""
    port.close()
    t0 = time.time()
    time.sleep(2)
    while time.time() - t0 < timeout:
        try:
            port.open(wait=2)
        except OSError:
            continue
        out = port.cmd("VERSION", 1.5)
        if "Firmware:" in out:
            print("back after %.1f s: %s" % (time.time() - t0,
                  re.search(r"Firmware: [^\r\n]*", out).group(0)))
            return out
        port.close()
        time.sleep(1)
    print("FAIL: no answer within %d s" % timeout)
    return None


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    port = Port(argv[0])
    what = argv[1]
    if what == "send":
        return 0 if send(port, argv[2]) else 1
    if what == "status":
        status(port)
        return 0
    if what == "install":
        if not install(port):
            return 1
        return 0 if wait_back(port) else 1
    if what == "cmd":
        print(port.cmd(" ".join(argv[2:]), 2.0).strip())
        return 0
    if what == "update":
        if not send(port, argv[2]):
            return 1
        t0 = time.time()
        while "Backup: ready" not in status(port):
            if time.time() - t0 > 120:
                print("FAIL: backup not ready after 120 s")
                return 1
            time.sleep(3)
        if not install(port):
            return 1
        if not wait_back(port):
            return 1
        status(port)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
