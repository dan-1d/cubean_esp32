#!/usr/bin/env python3
"""Poll a Cubean TC4 device over USB serial and report dropped/invalid samples.

This is a minimal, Artisan-free client used to decide where the periodic
"Air/Heat drop to 0" samples come from. It reproduces the same READ polling the
roasting host does (one ``READ`` per interval, one status line expected back) and
flags every poll that yields no status line or an invalid bean temperature.

Interpretation of the result (the ~205-poll periodicity question):

* If the same anomaly recurs every ~205 polls *here* (without Artisan), the
  glitch is in the device/USB request-response path (firmware).
* If it does *not* recur, the culprit is the host side (Artisan / OS USB stack),
  not the firmware.

Status line format (TC4/HiBean): ``0,<ET>,<BT>,<heat>,<fan>\\r\\n``.
ET is the -1.0 "probe invalid" sentinel, BT is the bean temperature.

Usage:
    python3 poll_tc4.py /dev/ttyACM0 --interval 0.2 --duration 120
    python3 poll_tc4.py COM11 --interval 0.2 --duration 120 --csv poll.csv

The baud rate is irrelevant for the native USB-Serial/JTAG CDC link and is only
passed through for completeness.
"""

from __future__ import annotations

import argparse
import sys
import time
from typing import List, Optional, Tuple

try:
    import serial  # pyserial
except ImportError:  # pragma: no cover - guidance for a missing dependency
    sys.stderr.write("pyserial is required: pip install -r requirements.txt\n")
    raise


INVALID_BT = -1.0


def parse_status(line: bytes) -> Optional[Tuple[float, float, float, float]]:
    """Parse ``0,<ET>,<BT>,<heat>,<fan>``; return (ET, BT, heat, fan) or None."""
    text = line.decode("ascii", errors="replace").strip()
    if not text or text.startswith("#"):
        return None
    fields = text.split(",")
    if len(fields) < 5:
        return None
    try:
        return float(fields[1]), float(fields[2]), float(fields[3]), float(fields[4])
    except ValueError:
        return None


def read_reply(ser: "serial.Serial", timeout_s: float) -> Optional[bytes]:
    """Read one CR/LF-terminated line within timeout_s; None on timeout."""
    deadline = time.monotonic() + timeout_s
    buf = bytearray()
    while time.monotonic() < deadline:
        chunk = ser.read(1)
        if not chunk:
            continue
        buf += chunk
        if chunk in (b"\n", b"\r"):
            return bytes(buf)
    return bytes(buf) if buf else None


def fmt_spacing(indices: List[int]) -> str:
    if len(indices) < 2:
        return "n/a"
    diffs = [indices[i + 1] - indices[i] for i in range(len(indices) - 1)]
    return ", ".join(str(d) for d in diffs)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", help="serial port, e.g. /dev/ttyACM0 or COM11")
    ap.add_argument("--baud", type=int, default=115200, help="baud (irrelevant for USB CDC; default 115200)")
    ap.add_argument("--interval", type=float, default=0.2, help="seconds between READ polls (default 0.2)")
    ap.add_argument("--duration", type=float, default=120.0, help="seconds to run (default 120)")
    ap.add_argument("--count", type=int, default=0, help="stop after N polls instead of --duration")
    ap.add_argument("--timeout", type=float, default=0.5, help="per-poll reply timeout in seconds (default 0.5)")
    ap.add_argument("--csv", default="", help="optional CSV output path")
    args = ap.parse_args()

    try:
        ser = serial.Serial(port=args.port, baudrate=args.baud, timeout=0.05, write_timeout=1.0)
    except serial.SerialException as exc:
        sys.stderr.write(f"cannot open {args.port}: {exc}\n")
        return 2

    csv_file = open(args.csv, "w", encoding="utf-8") if args.csv else None
    if csv_file:
        csv_file.write("poll,elapsed_s,bt,heat,fan,status\n")

    polls = 0
    valid = 0
    invalid_bt = 0
    no_reply = 0
    anomaly_polls: List[int] = []
    last_msg = ""

    start = time.monotonic()
    print(f"polling {args.port} every {args.interval:.3f}s (Ctrl-C to stop)")

    try:
        while True:
            if args.count and polls >= args.count:
                break
            if args.duration and (time.monotonic() - start) >= args.duration:
                break

            tick = start + polls * args.interval
            now = time.monotonic()
            if tick > now:
                time.sleep(tick - now)

            # Drop stale bytes so each poll is measured independently.
            ser.reset_input_buffer()
            ser.write(b"READ\r\n")
            ser.flush()

            reply = read_reply(ser, args.timeout)
            elapsed = tick - start
            status = "ok"
            bt = heat = fan = float("nan")

            if reply is None:
                status = "no_reply"
                no_reply += 1
            else:
                parsed = parse_status(reply)
                if parsed is None:
                    status = "unparsable"
                    no_reply += 1
                else:
                    _et, bt, heat, fan = parsed
                    if bt == INVALID_BT or bt < 0.0:
                        status = "invalid_bt"
                        invalid_bt += 1
                    else:
                        valid += 1

            if status != "ok":
                anomaly_polls.append(polls)
                msg = f"  poll {polls} t={elapsed:.2f}s -> {status} (bt={bt} heat={heat} fan={fan})"
                if msg != last_msg:
                    print(msg)
                    last_msg = msg

            if csv_file:
                csv_file.write(f"{polls},{elapsed:.3f},{bt},{heat},{fan},{status}\n")

            polls += 1
            if polls % 50 == 0:
                print(f"  ... {polls} polls, valid={valid}, invalid_bt={invalid_bt}, no_reply={no_reply}")

    except KeyboardInterrupt:
        print("\ninterrupted")
    finally:
        ser.close()
        if csv_file:
            csv_file.close()

    wall = time.monotonic() - start
    print("\n=== summary ===")
    print(f"polls={polls}  valid={valid}  invalid_bt={invalid_bt}  no_reply/unparsable={no_reply}")
    if polls > 1:
        print(f"effective cadence: {wall / (polls - 1):.3f} s/poll over {wall:.2f}s")
    print(f"anomaly polls: {anomaly_polls}")
    print(f"anomaly spacing (polls): {fmt_spacing(anomaly_polls)}")
    if len(anomaly_polls) >= 2:
        print("If spacing is ~205, the glitch follows the device/USB poll count "
              "(firmware path); if not, it is host-side.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
