# Cubean Roaster UART Wire Protocol

Authoritative source: `SkywalkerRoasterLab/Cubean/src/main.cpp` (the ESP32
System Controller firmware). This document records the byte layout exactly as
that firmware produces or consumes it.

## Sources

- **Firmware (authoritative):** `SkywalkerRoasterLab/Cubean/src/main.cpp`. This
  source file was originally obtained as `CubeanNovaHibeanArtisan-1.cpp` and was
  later renamed to `src/main.cpp` (noted in that file's header comment).
- **Wiki:** *Cubean* — <https://skywiki.coffee/books/modifications/page/cubean>
  (the reverse-engineering write-up; where it disagrees with `main.cpp` on the
  control-field offsets. Assume the reference source code is correct).

---

## Physical / framing

| Property | Value |
|---|---|
| Direction | Full-duplex UART between the ESP32 System Controller and the roaster's HW Control |
| Baud / format | 9600 baud, 8 data bits, no parity, 1 stop bit (8N1) |
| Interval | ~200 ms (controller sends at most every ~250 ms) |
| Frame length | 11 bytes |
| Start bytes | `0xFE 0xEF` |
| Markers | `0xAA` at `[8]`, `0x55` at `[9]` |
| Checksum | `sum(frame[0..9]) & 0xFF`, stored in `[10]` |

`feef_poll_frame()` validates only `frame[0] == 0xFE`, `frame[1] == 0xEF`, and
`frame[10] == calc_checksum_0_to_9(frame)`. The `AA 55` markers are **not**
individually validated; they only participate in the checksum.

`calc_checksum_0_to_9()`:

```
checksum = sum(frame[0..9]) & 0xFF      # 8-bit wrapping sum
```

---

## Controller → Roaster (the firmware's TX protocol)

Produced by `sendRoasterMessage()` in `main.cpp`.

| Idx | Field | Meaning |
|----|-------|---------|
| 0 | `0xFE` | start byte (`H1`) |
| 1 | `0xEF` | start byte (`H2`) |
| 2 | filter | active filter level, 1–5 (`FILTER` is 0–4 on the older 2-wire HW, 1–5 here) |
| 3 | `0x00` | unused / reserved |
| 4 | heat power | heater setting, 0–100 |
| 5 | fan speed | fan setting, 0–100 |
| 6 | mode / drum | `0x02` while `fan > 0`, else the drum value |
| 7 | `family \| state` | high nibble family (`0x20` LOW / `0x30` HIGH), low nibble state |
| 8 | `0xAA` | marker |
| 9 | `0x55` | marker |
| 10 | checksum | `sum([0..9]) & 0xFF` |

`RoasterState` low-nibble values (`main.cpp`):

| State | Value |
|---|---|
| Idle | `0x0` |
| Active | `0x5` |
| ActiveCoolingAuto | `0x6` |
| BeanCoolingLowTemp | `0x8` |
| BeanCoolingHighTemp | `0xE` |

Example (`main.cpp` layout): filter `5`, heat `8`, fan `3`, mode `0x02`, state
`0x25` → `FE EF 05 00 08 03 02 25 AA 55 23`
(checksum `0x23 = sum(FE EF 05 00 08 03 02 25 AA 55) & 0xFF`).

The firmware fills `[4]=currentHeat`, `[5]=fan`, `[6]=0x02`, and
`[7]=roast_family_from_temp(temp) | roasterState`.

> **Source discrepancy:** the public wiki's "TX Protocol" table
> (<https://skywiki.coffee/books/modifications/page/cubean>) places heat at
> `[5]` and fan at `[7]` (with a drum/cooler/fan state bitfield at `[4]`). This
> document follows `main.cpp` (heat at `[4]`, fan at `[5]`), which is the
> authoritative implementation. No wiki-derived frames are used below; all
> examples are generated from the `main.cpp` layout.

---

## Roaster → Controller (the firmware's RX protocol)

Consumed by `decodeCubeanTemp()` / `processRoasterFrame()` in `main.cpp`.

| Idx | Consumed by firmware? | Field | Meaning |
|----|----------------------|-------|---------|
| 0 | ✅ validated | `0xFE` | start byte (`H1`) |
| 1 | ✅ validated | `0xEF` | start byte (`H2`) |
| 2 | ✅ decoded | temperature MSB | high byte of the raw 12-bit ADC code |
| 3 | ✅ decoded | temperature LSB | low byte of the raw 12-bit ADC code |
| 4 | ❌ ignored | (unused) | debug print only |
| 5 | ❌ ignored | (unused) | debug print only |
| 6 | ❌ ignored | (unused / status) | not read |
| 7 | ❌ ignored on roaster stream | (unused / status) | only the **panel** stream uses `[7]` for `panelState` |
| 8 | ❌ not validated | `0xAA` | marker (covered by checksum) |
| 9 | ❌ not validated | `0x55` | marker (covered by checksum) |
| 10 | ✅ validated | checksum | `sum([0..9]) & 0xFF` |

Temperature decoding (mirrors `decodeCubeanTemp()` in the reference firmware):

```
raw = (frame[2] << 8) | frame[3]          # big-endian 16-bit, 12-bit ADC code, clamped 1..4094
x   = ln(raw / (4095 - raw))

LOW  family (below ~80 C):  y = 74.49 - 24.65*x - 0.24*x^3
HIGH family (above ~80 C):  y = -66.198*asin(clamp(0.00063224*raw - 1.4507, -1, 1)) + 162.93
HIGH poly3 (fallback only): y = 171.917 - 38.975*x + 0.536*x^3
```

Family selection priority:

1. **Manual override** — BOOT/"B" button (GPIO0) or configured curve. Highest
   priority; forces LOW or HIGH.
2. **Panel family** — while a panel frame is fresh (2 s TTL), use the high nibble
   of the panel's `[7]`: `0x00`/`0x20`/`0x60` = LOW, `0x30`/`0x70` = HIGH. An
   unrecognised nibble uses the HIGH poly3 fallback: pick LOW poly3 or HIGH
   poly3, whichever decoded value is closer to 80 °C (reference behaviour).
3. **Automatic** — first sample: raw ≥ 3820 can only be LOW, raw ≤ 1800 can only
   be HIGH, otherwise LOW (the reference default). Later samples: 78/80 °C
   thresholds with a 2 °C margin, continuity inside the band, a 2-sample
   debounce and a 1.5 s cooldown between switches. Auto output is rate-limited to
   4 °C/s, smoothed with EMA 0.3 and clamped to −10..300 °C. A 50 °C jump is
   rejected as implausible.

The two ADC ranges overlap: a raw code in ~1820..3797 can mean 8..80 °C on LOW
or 80..~184 °C on HIGH. A single sample cannot disambiguate that band, which is
why a roaster that is already hot at boot needs the panel family, the button, or
signal capture to find a native range/family byte. The BOOT/"B" button
(`cubean_curve_button`) forces HIGH on the first press and LOW on the second.

The `AA 55` markers are present in the stream and included in the checksum, but
the firmware does not test `frame[8]`/`frame[9]` directly.

### Notes and open questions

- The roaster frame is used **only** for temperature; `processRoasterFrame()`
  does not read `[4]`–`[7]`.
- Byte `[7]` is only meaningful on the **panel** UART: `getPanelMessage()` does
  `panelState = f[7]`. CuLink uses it (with a 2 s TTL) for curve/family selection
  in monitor mode. The roaster frame's `[7]` is not used for curve selection.
- The `READ` command reports the ESP32's **own** `currentHeat` / `currentFan`
  variables, not values read back from the roaster.
- It is *possible* (there is room in bytes `[4]`–`[7]`) that the roaster echoes
  its actual heat power and fan speed, most plausibly at `[4]`/`[5]` by
  symmetry with the control frame (or `[6]`/`[7]` per the "status" label in the
  wiki). However, no code in `main.cpp` parses these, and there is no verified
  capture, so this remains **unconfirmed**. Both the firmware and the simulator
  treat the roaster→controller frame as temperature-only until a bus capture
  proves otherwise.
- The separate `PT100Complete.ino` sketch is a **different** protocol (raw
  bit-banged, 6-byte TX / 7-byte RX, LSB-first pulses) and must not be used to
  infer these 11-byte offsets.

### Panel UART (separate from the roaster link)

The panel is a separate listen-only UART. Its frame is the same 11-byte
`FE EF … AA 55 CHK` shape, but `main.cpp` only consumes `panelPacket[7]`
(`panelState`, used to select the temperature curve family). It does not read
the other panel bytes.

In **monitor-only mode** this component taps exactly that line: GPIO43 becomes the
RX input of a second UART controller (UART1), the factory panel keeps driving the
HW Control over its own cable, and the ESP32 decodes the tapped frames with the
control-frame layout (`ControllerToRoasterFrame::deserialize()`), delivering them
through `IFrameListener::on_control_frame()`. See §3.1 of
`docs/spec_cubean_wire_protocol.md`.

The roaster link itself uses the ESP32-S3 default UART0 pins: GPIO44 is always
the roaster RX input (`Tx` from the roaster), while GPIO43 is the roaster TX
output in full-control mode and the panel `Tx` tap in monitor-only mode.

---

## Frame examples

All examples below are built from the `main.cpp` (formerly `CubeanNovaHibeanArtisan-1.cpp`) layout:

### Controller → roaster

Default command: filter `5`, heat `8` (`0x08`), fan `3` (`0x03`), mode `0x02`,
state `0x25` (LOW family | Active):

```
FE EF 05 00 08 03 02 25 AA 55 23
```

Full power: filter `5`, heat `100` (`0x64`), fan `100` (`0x64`), mode `0x02`,
state `0x25`:

```
FE EF 05 00 64 64 02 25 AA 55 E0
```

### Roaster → controller

Temperature raw `0x0DFC` (bytes `[4]/[5]` are not parsed by `main.cpp`):

```
FE EF 0D FC 00 00 02 25 AA 55 1C
```

Temperature raw `0x0008`:

```
FE EF 00 08 00 00 02 25 AA 55 1B
```

Checksum verification (first controller→roaster example):

```
FE + EF + 05 + 00 + 08 + 03 + 02 + 25 + AA + 55 = 0x323  ->  & 0xFF = 0x23
```

