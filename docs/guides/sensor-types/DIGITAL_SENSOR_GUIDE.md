# Digital Sensor Guide

**Float switches, level sensors, and digital inputs for preOBD**

---

## Overview

preOBD supports digital (on/off) sensors for monitoring fluid levels, door switches, and other binary states. The most common application is coolant level monitoring using a float switch.

---

## Quick Start

### Coolant Level Float Switch

```
SET 7 COOLANT_LEVEL FLOAT_SWITCH_NO     # or FLOAT_SWITCH_NC, see below
SAVE
```

`SET 7 APPLICATION COOLANT_LEVEL` picks `FLOAT_SWITCH_NO`.

---

## Available Digital Sensors

| Sensor ID | Description |
|-----------|-------------|
| `FLOAT_SWITCH_NO` | Float switch, normally open: closes on low level (default) |
| `FLOAT_SWITCH_NC` | Float switch, normally closed: opens on low level (fail-safe) |

Both read **1** when the level is OK and **0** when it is low, so alarms, logs
and CAN outputs are the same whichever switch you fit.

---

## Float Switch Types

"Normally" means at the normal (OK) fluid level.

### Normally Open (NO): `FLOAT_SWITCH_NO`

- Circuit is **open** at normal level
- Circuit **closes** when the level drops
- The usual warning-lamp sender: closing to ground is what lit the lamp
- **Not fail-safe:** an open circuit (no switch, broken wire, corroded
  connector) reads as level **OK**, so the alarm can never sound

### Normally Closed (NC): `FLOAT_SWITCH_NC`

- Circuit is **closed** at normal level
- Circuit **opens** when the level drops
- **Fail-safe:** an open circuit reads as level **low**, so a broken wire
  sounds the alarm

**Recommendation:** use an NC switch with `FLOAT_SWITCH_NC` where a missed
low level would do damage, such as coolant. Many stem-type reed float switches
change between NO and NC by turning the float over on its stem; check the
switch with a multimeter after flipping it.

---

## Wiring

### Float Switch to Ground (NO or NC)

```
MCU Pin 7 ─────────────── Float Switch Terminal 1
                                   │
                          Float Switch Terminal 2 ─── GND
```

The microcontroller's internal pull-up resistor is used: an open switch reads
HIGH, a closed one LOW. The sensor you pick says which of those means level
OK: open for `FLOAT_SWITCH_NO`, closed for `FLOAT_SWITCH_NC`.

### External Pull-Up (More Reliable)

```
VCC ──[10kΩ]──┬── MCU Pin 7
              │
              └── Float Switch ── GND
```

Using an external 10kΩ pull-up provides more reliable operation in noisy environments.

**VCC is the board's logic supply:** 3.3V on a Teensy, Feather F405 or ESP32-S3,
5V only on a Mega. Pulling a 3.3V board's pin up to 5V can damage it.

### With Noise Filtering

```
VCC ──[10kΩ]──┬── MCU Pin 7
              │
           [100nF]
              │
              └── Float Switch ── GND
```

The 100nF capacitor filters electrical noise from the engine bay.

---

## Configuration Examples

### Example 1: Basic Coolant Level

```
SET 7 COOLANT_LEVEL FLOAT_SWITCH_NC
SAVE
```

### Example 2: Multiple Level Sensors

```
SET 7 COOLANT_LEVEL FLOAT_SWITCH_NC
SET 7 ABBR COOL

SET 8 OIL_LEVEL FLOAT_SWITCH_NO
SET 8 ABBR OIL

SAVE
```

---

## Display and Alarms

### Display Output

A float switch reads **1** when the level is OK and **0** when it is low. Its
unit is `STATE`, which has no symbol.

- The LCD and OLED show **OK** or **LOW**.
- `LIST INPUTS`, serial CSV, the SD log and CAN outputs show the number, 1 or 0.

### Alarm Behavior

`SET <pin> COOLANT_LEVEL FLOAT_SWITCH_NO` (or `SET <pin> APPLICATION COOLANT_LEVEL`; likewise `OIL_LEVEL`) creates an alarm that
sounds when the switch reads **0** (level low), i.e. a floor of 0.5. There is no
warning tier: a switch is either OK or low. `RULE LIST` shows it as `BELOW 0.50`.

Configurations saved before this was fixed keep their old rule, which never
trips; run `RULE RESET <id>` on it, or set the floor yourself:

```
SET 7 ALARM MIN 0.5        # alarm when the switch reads 0 (low)
SAVE
```

---

## Hardware Selection

### Recommended Float Switches

**For coolant expansion tank:**
- Brass or stainless steel body (heat resistant)
- Normally closed (fail-safe, with `FLOAT_SWITCH_NC`)
- M10 or M12 thread
- 100°C+ temperature rating

**For fuel tank:**
- Stainless steel or plastic body
- Fuel-resistant materials
- Appropriate thread for tank fitting

### Mounting Considerations

- Mount vertically for accurate level detection
- Ensure float moves freely
- Consider thermal expansion of fluids
- Allow for coolant level changes when hot vs cold

---

## Troubleshooting

### Always shows LOW

**Check:**
1. The sensor matches the switch: `FLOAT_SWITCH_NC` on an NO switch reads
   LOW at normal level, and the other way round
2. Wiring connections (with `FLOAT_SWITCH_NC`, an open circuit reads LOW)
3. Float switch orientation (may be upside down)
4. Float movement (debris blocking?)
5. Measure resistance with multimeter at normal level:
   - NC switch should show ~0Ω
   - NO switch should show open circuit

### Always shows OK

**Check:**
1. Switch is actually connected: with `FLOAT_SWITCH_NO`, nothing connected
   reads OK
2. Pin number is correct
3. The sensor matches the switch (NO or NC)
4. Float is not stuck up

### Intermittent/Flickering

**Causes:**
- Loose connections
- Fluid sloshing
- Electrical noise

**Solutions:**
- Add 100nF capacitor
- Use external pull-up resistor
- Secure all connections
- Add debounce delay in code (advanced)

---

## Alternative Applications

Float switches can be used for:
- Coolant level monitoring
- Washer fluid level
- Fuel level (low warning)
- Oil level (in sump)
- Brake fluid level
- Power steering fluid level

---

## Safety Considerations

⚠️ **Coolant System:**
- Never open radiator cap when hot
- Use appropriate temperature-rated switches
- Mount securely to prevent leaks

⚠️ **Fuel System:**
- Use fuel-rated switches and wiring
- Keep electrical connections away from fuel
- Ground properly to prevent static

⚠️ **Fail-Safe Design:**
- Use NC switches with `FLOAT_SWITCH_NC` for safety-critical applications
- A broken wire should trigger alarm, not mask problem

---

## Custom Digital Inputs

For other digital sensors (door switches, limit switches, etc.), use the same
float switch sensors: `FLOAT_SWITCH_NO` reads 1 while the switch is open,
`FLOAT_SWITCH_NC` while it is closed.

```
SET 9 COOLANT_LEVEL FLOAT_SWITCH_NO
SET 9 ABBR DOOR
SAVE
```

The display name can be customized to match your application. The LCD and OLED
still show OK/LOW for it.

---

## See Also

- [SENSOR_SELECTION_GUIDE.md](SENSOR_SELECTION_GUIDE.md) - Complete sensor catalog
- [PIN_REQUIREMENTS_GUIDE.md](../hardware/PIN_REQUIREMENTS_GUIDE.md) - Pin type requirements

