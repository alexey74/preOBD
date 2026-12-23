# preOBD bootloader (Feather STM32F405)

A small bootloader for the `feather_f405_ota` build: it installs firmware
updates staged on the Feather's SPI flash, gives a new firmware three starts
to confirm itself, and otherwise puts the previous firmware and its
configuration back. Only that build needs it; the plain `feather_f405` build
runs without it.

## Put it on, then the firmware

```bash
cd bootloader && pio run -t upload && cd ..   # once per board
pio run -e feather_f405_ota -t upload         # the firmware, as often as you like
```

- A board running preOBD is rebooted into USB DFU on its own. A blank board
  needs a jumper from **B0** to **3.3V** and a reset for the first upload.
- Between the two uploads, the bootloader finds no firmware to start. It
  blinks the red LED (D13) three times, three rounds, then waits in USB DFU,
  so the firmware upload reaches it without the jumper. If the board ran
  `feather_f405_ota` before, it restores that firmware instead (about 20 s).
- The configuration starts from defaults when a board moves between
  `feather_f405` and `feather_f405_ota`. Save it first with
  `SYSTEM DUMP JSON`, and load it back with `JSON IMPORT`.
- Back to the plain build: `pio run -e feather_f405 -t upload` replaces the
  bootloader.

## Updating

Stage and install with `SYSTEM UPDATE`
([commands](../docs/reference/SERIAL_COMMANDS.md#firmware-update-feather-stm32f405)).
Outputs and relays are off for about 20 s while an update installs.

## Inside

- Flash sectors 0–1 (32 KB); the configuration sits in sectors 2–3 and the
  firmware from `0x08010000`. Bare metal (CMSIS), no Arduino.
- The install, test-boot and rollback logic is `lib/ota_common`, shared with
  the firmware and with native tests that cut power at every flash write.
- The SPI flash driver is `lib/ota_stm32f4`.
- An update never rewrites the bootloader; only a USB upload does.
