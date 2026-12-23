#!/usr/bin/env python3
"""ota_ble.py - stage a main-MCU firmware update over BLE through the nRF
(OTA Control ...0040 / OTA Data ...0041; formats in ble_gatt_defs.h,
PREOBD_OTA_*; OTA_PLAN.md §7, M2). bleak, so it runs on the Mac.

    ota_ble.py send .pio/build/feather_f405_ota/firmware.ota
    ota_ble.py send FILE --drop-at 100000   # disconnect there, reconnect, resume
    ota_ble.py send FILE --wait-backup      # ...and wait for BACKUP_READY
    ota_ble.py query
    ota_ble.py abort
    ota_ble.py reset-mcu                    # honoured only if the MCU is silent 10 s

Installing stays a CLI line in CONFIG mode (SYSTEM UPDATE INSTALL CONFIRM),
over BLE (tools/bench/ble_probe.py cli) or USB (ota_usb.py install). Never
SAVEs anything. Needs a free nRF BLE slot.
"""
import argparse
import asyncio
import struct
import sys
import time

from bleak import BleakClient, BleakScanner

BASE = "4f424400-7072-654f-4244-00000000{:04x}"
SVC = BASE.format(0x0001)
CTRL, DATA = BASE.format(0x0040), BASE.format(0x0041)

OP = {"BEGIN": 1, "DATA": 2, "END": 3, "ABORT": 4, "QUERY": 5, "RESET_MCU": 0x10}
CODES = ["OK", "RESUME", "BAD_MANIFEST", "WRONG_BOARD", "TOO_BIG", "BUSY", "OUT_OF_ORDER",
         "FLASH_ERROR", "HASH_FAIL", "STAGED", "BACKUP_READY", "NOT_STARTED", "OLD_BOOTLOADER",
         "WAIT", "NO_FLASH", "BAD_REQUEST", "BACKUP_FAILED", "REFUSED", "RESET_SENT", "NO_LINK"]
STATES = ["IDLE", "CONFIRMED", "RECEIVING", "STAGED", "BACKUP_READY", "INSTALL_REQUESTED",
          "INSTALLING", "TESTING", "ROLLBACK", "ROLLED_BACK"]
FATAL = {"BAD_MANIFEST", "WRONG_BOARD", "TOO_BIG", "BUSY", "FLASH_ERROR", "HASH_FAIL",
         "NO_FLASH", "OLD_BOOTLOADER", "BACKUP_FAILED", "BAD_REQUEST"}
MANIFEST = 64
QUIET_S = 2.0      # no STATUS this long with frames out: QUERY


class Status:
    def __init__(self, b):
        _, self.op, self.state, code, self.next, self.window = struct.unpack("<BBBBIB", b)
        self.code = CODES[code] if code < len(CODES) else "code%d" % code

    def __str__(self):
        st = "nRF" if self.state == 0xFF else (STATES[self.state] if self.state < len(STATES) else self.state)
        return "%s (op %d, %s, next=%d, window=%d)" % (self.code, self.op, st, self.next, self.window)


async def find():
    d = await BleakScanner.find_device_by_filter(
        lambda d, ad: SVC in [u.lower() for u in ad.service_uuids] or (d.name or "").startswith("preOBD"),
        timeout=15)
    if d is None:
        sys.exit("no preOBD BLE device advertising")
    return d


class Link:
    def __init__(self):
        self.q = asyncio.Queue()
        self.c = None

    async def open(self):
        dev = await find()
        self.c = BleakClient(dev)
        await self.c.connect()
        await self.c.start_notify(CTRL, lambda _, d: self.q.put_nowait(Status(bytes(d))))
        return dev

    async def close(self):
        if self.c and self.c.is_connected:
            await self.c.disconnect()

    async def ctrl(self, data):
        await self.c.write_gatt_char(CTRL, data, response=True)

    async def status(self, timeout):
        try:
            return await asyncio.wait_for(self.q.get(), timeout)
        except asyncio.TimeoutError:
            return None

    async def ask(self, op, payload=b"", timeout=3.0):
        """Send a Control op and return the STATUS answering it."""
        await self.ctrl(bytes([OP[op]]) + payload)
        end = time.time() + timeout
        while time.time() < end:
            s = await self.status(end - time.time())
            if s and s.op == OP[op]:
                return s
        return None


async def send(path, drop_at, wait_backup):
    img = open(path, "rb").read()
    total = len(img)
    link = Link()
    dev = await link.open()
    chunk = max(20, min(240, link.c.mtu_size - 3 - 4))
    print("connected %s MTU %d, %d B per write, %d B to send" % (dev.name, link.c.mtu_size, chunk, total))
    t0 = time.time()
    s = await link.ask("BEGIN", img[:MANIFEST])
    if not s:
        print("FAIL: no answer to BEGIN")
        return False
    print("BEGIN:", s)
    if s.code not in ("OK", "RESUME"):
        return False
    acked, window, sent = s.next, s.window, s.next
    last_heard, last_print, writes, resends, dropped = time.time(), 0, 0, 0, drop_at is None
    done = None
    while True:
        # Drain whatever STATUS arrived.
        while True:
            try:
                st = link.q.get_nowait()
            except asyncio.QueueEmpty:
                break
            last_heard = time.time()
            if st.state == 0xFF:
                print("nRF:", st)
                if st.code == "BUSY":
                    return False
                continue
            if st.code in FATAL:
                print("FAIL:", st)
                return False
            if st.code == "NOT_STARTED":     # the MCU reset: BEGIN again resumes
                s = await link.ask("BEGIN", img[:MANIFEST])
                print("  MCU lost the transfer; re-BEGIN:", s)
                if not s or s.code not in ("OK", "RESUME"):
                    return False
                acked, window, sent = s.next, s.window, s.next
                last_heard = time.time()
                continue
            acked = max(acked, st.next) if st.code != "OUT_OF_ORDER" else st.next
            window = st.window
            if st.code == "OUT_OF_ORDER" or sent < acked:
                if sent != acked:
                    resends += 1
                sent = acked
            if st.code in ("STAGED", "BACKUP_READY"):
                done = st
        if done and (done.code == "BACKUP_READY" or not wait_backup):
            break
        if done and wait_backup:
            s = await link.status(60)
            if s is None:
                print("FAIL: no BACKUP_READY within 60 s")
                return False
            link.q.put_nowait(s)
            continue

        if not dropped and sent >= drop_at:
            dropped = True
            print("  dropping BLE at %d" % sent)
            await link.close()
            await asyncio.sleep(2)
            await link.open()
            s = await link.ask("BEGIN", img[:MANIFEST])
            print("  re-BEGIN:", s)
            if not s or s.code not in ("OK", "RESUME"):
                return False
            acked, window, sent = s.next, s.window, s.next
            last_heard = time.time()
            continue

        inflight = (sent - acked + chunk - 1) // chunk
        if sent < total and window > 0 and inflight < window:
            n = min(chunk, total - sent)
            await link.c.write_gatt_char(DATA, struct.pack("<I", sent) + img[sent:sent + n], response=False)
            sent += n
            writes += 1
            if sent - last_print >= 64 * 1024:
                last_print = sent
                print("  %d / %d B, %.0f s" % (sent, total, time.time() - t0))
            continue

        s = await link.status(0.5)
        if s:
            link.q.put_nowait(s)
        elif time.time() - last_heard > QUIET_S:
            q = await link.ask("QUERY")
            last_heard = time.time()
            if q:
                print("  quiet; QUERY:", q)
                link.q.put_nowait(q)
    dt = time.time() - t0
    print("DONE: %s; %d B in %.1f s (%.1f KB/s), %d writes, %d go-backs"
          % (done.code, total, dt, total / 1024 / dt, writes, resends))
    await link.close()
    return True


async def one(op):
    link = Link()
    await link.open()
    s = await link.ask(op, timeout=5)
    print(op + ":", s)
    await link.close()
    return s is not None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["send", "query", "abort", "reset-mcu"])
    ap.add_argument("file", nargs="?")
    ap.add_argument("--drop-at", type=int, help="disconnect once this offset is sent, then resume")
    ap.add_argument("--wait-backup", action="store_true", help="wait for BACKUP_READY after STAGED")
    a = ap.parse_args()
    if a.cmd == "send":
        if not a.file:
            ap.error("send needs a file")
        ok = asyncio.run(send(a.file, a.drop_at, a.wait_backup))
    else:
        ok = asyncio.run(one({"query": "QUERY", "abort": "ABORT", "reset-mcu": "RESET_MCU"}[a.cmd]))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
