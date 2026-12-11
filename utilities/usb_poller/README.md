# TC4 USB poller (host-vs-firmware isolation for the "Air/Heat = 0" drops)

`poll_tc4.py` is a tiny pyserial client that polls a Cubean TC4 device over the
native USB-Serial/JTAG port (the same link Artisan uses), with **no Artisan**.
It was added to decide whether the periodic Heat/Fan "0" samples come from the
firmware or the host.

## Why

Analysis of the roast and synthetic `.alog` recordings showed the "0" samples are
not panel values: each one is an *invalid* sample (BT = -1.0, extras = 0) that
Artisan records when a `READ` poll yields no valid status line. The anomaly
recurred roughly every **205 polls** regardless of sample interval, and it also
appeared with the synthetic data source (no roaster/panel). That points at the
poll/record path. This poller removes Artisan from the loop:

- anomaly recurs here at ~205 polls -> the device/USB request-response path is
  responsible (firmware);
- anomaly does not recur here -> the host (Artisan / OS USB stack) is responsible.

## Install

```sh
python3 -m pip install -r requirements.txt   # pyserial
```

## Run

```sh
# Linux / macOS
python3 poll_tc4.py /dev/ttyACM0 --interval 0.2 --duration 120 --csv poll.csv

# Windows
python3 poll_tc4.py COM11 --interval 0.2 --duration 120
```

Match the real roast cadence (`--interval 0.5`) or push it (`0.2`) — run long
enough for at least two anomalies (~2 × 205 polls).

| Flag | Meaning |
|---|---|
| `port` | `/dev/ttyACM0`, `COM11`, ... (baud is ignored by USB CDC) |
| `--interval` | seconds between `READ` polls (default `0.2`) |
| `--duration` / `--count` | stop after N seconds / N polls |
| `--timeout` | per-poll reply timeout (default `0.5`) |
| `--csv` | write `poll,elapsed_s,bt,heat,fan,status` per poll |

## Output

Each anomaly is printed as it happens, and the summary lists the anomaly poll
indices and their spacing:

```
=== summary ===
polls=450  valid=448  invalid_bt=0  no_reply/unparsable=2
effective cadence: 0.201 s/poll over 90.20s
anomaly polls: [189, 394]
anomaly spacing (polls): 205
If spacing is ~205, the glitch follows the device/USB poll count (firmware path); if not, it is host-side.
```

`status` values: `ok`, `invalid_bt` (a line was parsed but BT < 0), `no_reply`
(nothing arrived within `--timeout`), `unparsable` (garbage / incomplete line).

## Notes

- The native USB-Serial/JTAG link ignores the configured baud rate; any value
  works.
- `reset_input_buffer()` before each `READ` keeps polls independent, so a late
  reply shows up as `no_reply` rather than being attributed to the next poll.
- On Windows, the device appears as a `COMx`; close Artisan (or any other
  program) first so this tool owns the port.
