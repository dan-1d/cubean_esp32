# protocol_reverse_engineering

Host-side decoding and analysis of the Cubean roaster's UART traffic, recorded
with [SigRok](https://sigrok.org/) logic captures.

```
analyze_sigrok_capture.py          # the analyzer (stdlib only)
cubean_roaster_engineering/        # the captures (.sr) and SigRok views (.pvs)
analysis/                          # generated report, per-frame CSV and JSON
CAPTURE_FINDINGS.md                # narrative write-up of the conclusions
```

## Run

```sh
# analyse all captures in cubean_roaster_engineering/ and regenerate analysis/
python3 utilities/protocol_reverse_engineering/analyze_sigrok_capture.py

# one capture, explicit outputs
python3 utilities/protocol_reverse_engineering/analyze_sigrok_capture.py \
  utilities/protocol_reverse_engineering/cubean_roaster_engineering/logic_trace--panel_and_roaster--initial_heat.sr \
  --report /tmp/initial_heat.md --csv /tmp/initial_heat.csv

# sanity-check checksum, UART framing and temperature curves
python3 utilities/protocol_reverse_engineering/analyze_sigrok_capture.py --self-test
```

Outputs (defaults):

| file | contents |
|---|---|
| `analysis/cubean_roaster_capture_analysis.md` | full Markdown report: decode stats, field map, temperature/state/mode/door findings, per-capture timelines, bit-level appendix |
| `analysis/frames.csv` | one row per decoded transaction (control and status), with all decoded fields and both temperature candidates |
| `analysis/summary.json` | compact JSON summary (optional via `--json`) |

## Options

| option | meaning |
|---|---|
| `captures ...` | `.sr` files or directories (default: `cubean_roaster_engineering/`) |
| `--report PATH` / `--no-report` | Markdown report path / disable |
| `--csv PATH` / `--no-csv` | per-frame CSV path / disable |
| `--json PATH` | optional JSON summary |
| `--baud N` | protocol baud (default 9600 8N1) |
| `--samples-per-bit X` | override the auto-detected bit period |
| `--samplerate X` | override the effective sample rate for timestamps |
| `--map D0=control,D1=status` | force the channel directions |
| `--family-ttl S` | seconds a panel family nibble stays authoritative (default 2.0) |
| `--bits N` | bit-level example frames per channel (0 disables, default 1) |
| `--probes D0,D1` | restrict probes to decode |
| `--self-test` | run the built-in checks |
| `--quiet` | suppress progress output |

## What it decodes

`.sr` is a SigRok v2 ZIP (`version`, `metadata`, raw `logic-1-N` samples;
1 byte/sample here, one bit per probe). For each probe the tool:

1. extracts the bit stream, folds 1-sample glitches into their neighbour and
   auto-detects the bit period (run-length histogram + checksum-frame scoring,
   preferring the metadata-derived rate when it validates),
2. decodes 9600 8N1 (start, 8 data bits LSB-first, stop) and keeps the raw
   samples of all ten bit cells,
3. assembles and checksums the 11-byte `FE EF … AA 55 CHK` transactions,
4. classifies the two probes as **control** (panel → HW control) and **status**
   (roaster → controller) and pairs each control frame with its response,
5. decodes every documented field plus the undocumented status byte `[6]`, and
6. decodes temperature with the LOW/HIGH curves from
   `components/cubean_metric_handler`, using the panel family nibble (2 s TTL)
   and the firmware's 50 °C continuity guard.

Every transaction's 10 UART bit cells and the per-bit activity of each byte are
included in the report's bit-level appendix.

## Headline findings

See [`../../docs/cubean_wire_protocol.md`](../../docs/cubean_wire_protocol.md)
for the protocol text and [`CAPTURE_FINDINGS.md`](CAPTURE_FINDINGS.md) for the
full evidence. In short:

- **Temperature** is a 12-bit raw ADC code at status `[2]/[3]`, big-endian,
  decoded with two overlapping curves selected by panel `[7]` bit 4
  (`0x20/0x30`, also `0x60/0x70`). The ~80 °C hand-off happens at raw ≈1820 on
  LOW and ≈3800 on HIGH; the panel nibble leads the raw range change by ~0.4 s,
  so a continuity guard is required.
- **State** is the `[7]` low nibble. `0x0` idle also gates the heater (heat
  setpoints are ignored while idle), `0x5` active/heat-up, `0x6` appears at
  roast/cool boundaries, `0x8` low-temperature bean cooling, `0xE`
  high-temperature bean cooling/drop. `0x1` is undocumented.
- **Drum control** is the control `[6]` byte, but as a *mode*: `0x00` stopped,
  `0x01` cooling, `0x02` roast. It is not `0x02` whenever `fan > 0`.
- **Door open** has no dedicated bit in these captures; the drop-like event only
  changes the state nibble to `0xE`, with no change in status `[4]`–`[7]`.
- **Status `[6]` is not reserved**: `[4]`, `[5]`, `[7]` are always `0x00`, but
  `[6]` is a slowly-varying value while the machine runs (`0x00` idle,
  `0x09`–`0x1D` running). `main.cpp` does not parse it.
