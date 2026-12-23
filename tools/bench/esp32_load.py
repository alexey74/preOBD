#!/usr/bin/env python3
"""BLE load for the ESP32-S3 built-in BLE (HM-10 layout, console on ESP32_BT), from the Mac.

    python3 tools/bench/esp32_load.py SECONDS [PERIOD_S]

Holds one BLE connection for SECONDS, sends a rotation of read-only CLI commands
(SYSTEM STATUS, LIST INPUTS, ALARM STATUS, VERSION) every PERIOD_S (default 3),
and prints each command's round-trip time plus min/median/max and any drops.
Run it while the bench Pi logs the USB console (tools/bench/esp32_session.py) to
compare USB CSV cadence and USB command latency idle vs under BLE load.

Needs: console secondary on ESP32_BT (CONSOLE TRANSPORT ESP32_BT SECONDARY, RAM
only) and no ELM327 output on ESP32_BT. No wiring beyond the console UART.
Never SAVEs; sends only the read-only commands above.
"""
import asyncio, sys, time, statistics
from bleak import BleakClient, BleakScanner

HM10 = "0000ffe0-0000-1000-8000-00805f9b34fb"
FFE1 = "0000ffe1-0000-1000-8000-00805f9b34fb"
CMDS = ["SYSTEM STATUS", "LIST INPUTS", "ALARM STATUS", "VERSION"]


async def main(total, period):
    dev = await BleakScanner.find_device_by_filter(
        lambda d, ad: (ad.local_name or d.name or "") == "preOBD"
        or HM10 in [u.lower() for u in ad.service_uuids], timeout=20)
    if dev is None:
        sys.exit("no ESP32 preOBD advertising")
    buf, rtts, fails = bytearray(), [], 0
    async with BleakClient(dev) as c:
        print(f"connected {dev.address} mtu {c.mtu_size}")
        await c.start_notify(FFE1, lambda _, d: buf.extend(d))
        t_end, i = time.time() + total, 0
        while time.time() < t_end:
            line = CMDS[i % len(CMDS)]
            i += 1
            buf.clear()
            data = (line + "\r\n").encode()
            t = time.time()
            for k in range(0, len(data), 20):
                await c.write_gatt_char(FFE1, data[k:k + 20], response=True)
            while time.time() - t < 10:
                await asyncio.sleep(0.02)
                if buf.rstrip().endswith(b">"):
                    break
            dt = time.time() - t
            ok = buf.rstrip().endswith(b">")
            fails += not ok
            rtts.append(dt)
            print(f"{time.strftime('%H:%M:%S')} {line!r}: {dt:.2f} s, {len(buf)} B, {'ok' if ok else 'NO PROMPT'}")
            await asyncio.sleep(period)
        still = c.is_connected
    r = sorted(rtts)
    print(f"n={len(r)} fails={fails} min={r[0]:.2f} med={statistics.median(r):.2f} max={r[-1]:.2f} connected_at_end={still}")


asyncio.run(main(float(sys.argv[1]), float(sys.argv[2]) if len(sys.argv) > 2 else 3.0))
