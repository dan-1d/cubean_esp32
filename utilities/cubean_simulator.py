#!/usr/bin/env python3
"""Cubean coffee-roaster UART simulator.

Stands in for the Cubean roaster's HW Control on the firmware's
``ROASTER_UART`` (ESP-IDF ``UART_NUM_1``) as a full-duplex virtual UART:

* Emits **roaster -> controller** status frames every 200 ms. Over one
  simulated minute (300 ticks) the reported **temperature** climbs from
  ``0x08`` (8) by ``+2`` each tick. The temperature is written to the status
  frame's big-endian 16-bit field at ``[2]/[3]`` exactly as
  ``decodeCubeanTemp()`` reads it. Heat and fan are *not* driven by the
  roaster and are emitted as ``0``.
* Reads and parses **controller -> roaster** control frames written by the
  ESP32 and logs the decoded filter / **heat power** / **fan speed** / mode /
  state.

By default the sweep is in degrees C (8, 10, 12, ...), encoded to the raw code
the firmware's ``decodeCubeanTemp()`` expects; ``--temp-unit raw`` instead
increments the raw 12-bit code itself.

Byte layout and checksum are taken from the authoritative firmware source
``SkywalkerRoasterLab/Cubean/src/main.cpp``:

    [0]=0xFE [1]=0xEF
    [2]=filter(1..5)  [3]=0x00       (control frame, ctrl -> roaster)
    [2]=temp MSB      [3]=temp LSB   (status frame, roaster -> ctrl; raw BE 12-bit)
    [4]=heat(0..100)  [5]=fan(0..100)  (control frame only; status emits 0)
    [6]=mode/drum     [7]=family|state (0x20 LOW | 0x05 Active == 0x25)
    [8]=0xAA [9]=0x55 [10]=sum([0..9]) & 0xFF

Only the Python standard library is used, so it runs unchanged inside the
ESP-IDF Docker image (``idf`` service) alongside QEMU.
"""

from __future__ import annotations

import argparse
import csv
import errno
import math
import os
import pty
import selectors
import socket
import sys
import termios
import time
import tty
from dataclasses import dataclass, field
from datetime import datetime
from typing import Optional

# ---------------------------------------------------------------------------
# Protocol constants (authoritative: Cubean/src/main.cpp)
# ---------------------------------------------------------------------------
H1 = 0xFE
H2 = 0xEF
FRAME_LEN = 11
MARKER_A = 0xAA
MARKER_B = 0x55

FILTER_BYTE = 2
HEAT_BYTE = 4
FAN_BYTE = 5
MODE_BYTE = 6
STATE_BYTE = 7
CHECK_BYTE = 10

TEMP_MSB_BYTE = 2
TEMP_LSB_BYTE = 3

ADC_MAX = 4095
HEAT_FAN_MAX = 100

# LOW-family curve coefficients (below ~80 C) from main.cpp.
LOW_A, LOW_B, LOW_C = 74.49, -24.65, -0.24

STATE_IDLE = 0x0
STATE_ACTIVE = 0x5
FAMILY_LOW = 0x20
FAMILY_HIGH = 0x30
DEFAULT_STATE = FAMILY_LOW | STATE_ACTIVE  # 0x25
DEFAULT_MODE = 0x02


def clamp(value: int, low: int, high: int) -> int:
    """Clamp ``value`` into the inclusive ``[low, high]`` range."""
    return max(low, min(high, value))


def calc_checksum(frame: bytes) -> int:
    """Return ``sum(frame[0..9]) & 0xFF`` (``calc_checksum_0_to_9``)."""
    return sum(frame[:CHECK_BYTE]) & 0xFF


def checksum_ok(frame: bytes) -> bool:
    """Validate the 11-byte ``FE EF ... AA 55 CHK`` framing and checksum."""
    return (
        len(frame) == FRAME_LEN
        and frame[0] == H1
        and frame[1] == H2
        and calc_checksum(frame) == frame[CHECK_BYTE]
    )


def temp_c_from_raw_low(raw: int) -> float:
    """Decode a raw RTD code with the LOW-family curve."""
    raw = clamp(int(raw), 1, ADC_MAX - 1)
    x = math.log(raw / float(ADC_MAX - raw))
    return LOW_A + LOW_B * x + LOW_C * (x * x * x)


def raw_from_temp_c_low(target_c: float) -> int:
    """Inverse of :func:`temp_c_from_raw_low` (decreasing -> bisect)."""
    lo, hi = 1, ADC_MAX - 1
    for _ in range(60):
        mid = (lo + hi) // 2
        if temp_c_from_raw_low(mid) > target_c:
            lo = mid + 1
        else:
            hi = mid
    return clamp(lo, 0, 0xFFFF)


# HIGH-family decode (``eval_asin()`` in main.cpp) used for the optional
# Celsius-domain sweep; the default sweep is in raw ADC-code units.
HIGH_SLOPE = 0.00063224
HIGH_OFFSET = 1.4507
HIGH_GAIN = 66.198
HIGH_INTERCEPT = 162.93
HIGH_BOUNDARY_C = 80.0


def temp_c_from_raw_high(raw: int) -> float:
    """Decode a raw RTD code with the HIGH-family curve (``eval_asin``)."""
    arg = max(-1.0, min(1.0, HIGH_SLOPE * int(raw) - HIGH_OFFSET))
    return -HIGH_GAIN * math.asin(arg) + HIGH_INTERCEPT


def encode_temp_raw(value: float, unit: str) -> int:
    """Convert a sweep value to the big-endian raw code stored at ``[2]/[3]``.

    ``unit="raw"`` treats ``value`` directly as the 12-bit ADC code.
    ``unit="celsius"`` treats ``value`` as degrees C and inverts the firmware
    curve (LOW below 80 C, HIGH above) so the reported temperature tracks it.
    """
    if unit == "celsius":
        if value < HIGH_BOUNDARY_C:
            return raw_from_temp_c_low(value)
        # Invert y = -gain*asin(slope*raw - offset) + intercept. ``s`` is the
        # asin argument in radians, so clamp it to +/-pi/2 (the asin domain), not
        # +/-1 rad; clamping to 1 rad mis-encodes 80..96 C by a few degrees.
        s = max(-math.pi / 2.0, min(math.pi / 2.0, (HIGH_INTERCEPT - value) / HIGH_GAIN))
        arg = math.sin(s)
        raw = (arg + HIGH_OFFSET) / HIGH_SLOPE
        return int(round(max(0.0, min(float(ADC_MAX), raw))))
    return clamp(int(value), 0, ADC_MAX)


# ---------------------------------------------------------------------------
# Frame construction / parsing
# ---------------------------------------------------------------------------
def build_status_frame(
    heat: int,
    fan: int,
    *,
    temp_raw: int = 0x0000,
    mode: int = DEFAULT_MODE,
    state: int = DEFAULT_STATE,
) -> bytes:
    """Build a roaster -> controller status frame (11 bytes)."""
    frame = bytearray(FRAME_LEN)
    frame[0] = H1
    frame[1] = H2
    frame[TEMP_MSB_BYTE] = (int(temp_raw) >> 8) & 0xFF
    frame[TEMP_LSB_BYTE] = int(temp_raw) & 0xFF
    frame[HEAT_BYTE] = clamp(int(heat), 0, HEAT_FAN_MAX)
    frame[FAN_BYTE] = clamp(int(fan), 0, HEAT_FAN_MAX)
    frame[MODE_BYTE] = int(mode) & 0xFF
    frame[STATE_BYTE] = int(state) & 0xFF
    frame[8] = MARKER_A
    frame[9] = MARKER_B
    frame[CHECK_BYTE] = calc_checksum(frame)
    return bytes(frame)


@dataclass
class ControlFrame:
    """Decoded controller -> roaster control frame."""

    filter: int
    heat: int
    fan: int
    mode: int
    family: int
    state: int
    raw: bytes = field(repr=False)

    def describe(self) -> str:
        return (
            f"filter={self.filter} heat={self.heat} fan={self.fan} "
            f"mode=0x{self.mode:02X} family=0x{self.family:02X} "
            f"state=0x{self.state:X}"
        )


def parse_control_frame(frame: bytes) -> Optional[ControlFrame]:
    """Decode a controller -> roaster frame, or return ``None`` if invalid."""
    if not checksum_ok(frame):
        return None
    return ControlFrame(
        filter=frame[FILTER_BYTE],
        heat=frame[HEAT_BYTE],
        fan=frame[FAN_BYTE],
        mode=frame[MODE_BYTE],
        family=frame[STATE_BYTE] & 0xF0,
        state=frame[STATE_BYTE] & 0x0F,
        raw=bytes(frame),
    )


class FrameParser:
    """Incremental ``FE EF`` frame finder mirroring ``feef_poll_frame()``.

    Scans a byte stream for ``FE EF`` headers, accumulates 11-byte frames and
    drops anything with a bad checksum while resynchronising on the next
    ``FE EF``, so partial or noisy frames never misalign the stream.
    """

    def __init__(self) -> None:
        self._buf = bytearray()

    def reset(self) -> None:
        self._buf.clear()

    def feed(self, data: bytes) -> list:
        """Feed bytes; return every complete, checksum-valid frame."""
        self._buf.extend(data)
        frames = []
        while True:
            start = self._buf.find(bytes((H1, H2)))
            if start < 0:
                # Keep a trailing H1 in case the next chunk starts with H2.
                if self._buf[-1:] == bytes((H1,)):
                    del self._buf[: len(self._buf) - 1]
                else:
                    self._buf.clear()
                break
            if start:
                del self._buf[:start]
            if len(self._buf) < FRAME_LEN:
                break
            candidate = bytes(self._buf[:FRAME_LEN])
            if checksum_ok(candidate):
                frames.append(candidate)
                del self._buf[:FRAME_LEN]
            else:
                del self._buf[:1]  # overlap resync
        return frames


def format_hex(data: bytes) -> str:
    """Render bytes as space-separated uppercase hex pairs."""
    return " ".join(f"{b:02X}" for b in data)


# ---------------------------------------------------------------------------
# Transports (virtual UART links)
# ---------------------------------------------------------------------------
class Link:
    """A bidirectional byte link (or write-only for ``--stdout``)."""

    note = ""

    def fileno(self) -> Optional[int]:
        return None

    def write(self, data: bytes) -> None:
        raise NotImplementedError

    def read(self, size: int = 256) -> Optional[bytes]:
        """Return bytes, ``b""`` when nothing is pending, or ``None`` on EOF."""
        return None

    def close(self) -> None:
        pass


class StdoutLink(Link):
    """Write-only transport: stream raw frames to ``stdout``."""

    note = "stdout (write-only, no control-frame reads)"

    def write(self, data: bytes) -> None:
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()

    def close(self) -> None:
        try:
            sys.stdout.buffer.flush()
        except Exception:
            pass


class SocketLink(Link):
    """Client byte link over AF_UNIX / AF_INET.

    The socket is left blocking: the run loop only reads when ``select()``
    reports it readable, and ``sendall`` of an 11-byte frame cannot deadlock
    in practice for a serial chardev peer.
    """

    def __init__(self, sock: socket.socket, note: str) -> None:
        self._sock = sock
        self.note = note
        self._sock.settimeout(None)

    def fileno(self) -> Optional[int]:
        return self._sock.fileno()

    def write(self, data: bytes) -> None:
        self._sock.sendall(data)

    def read(self, size: int = 256) -> Optional[bytes]:
        try:
            data = self._sock.recv(size)
        except OSError:
            return None
        return data if data else None

    def close(self) -> None:
        try:
            self._sock.close()
        except OSError:
            pass


def open_unix_client(path: str, retry_s: float) -> SocketLink:
    deadline = time.monotonic() + max(0.0, retry_s)
    last_err: Optional[Exception] = None
    while True:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.connect(path)
            return SocketLink(sock, f"unix client {path}")
        except OSError as exc:
            sock.close()
            last_err = exc
            if time.monotonic() >= deadline:
                raise SystemExit(f"could not connect to {path}: {exc}") from exc
            time.sleep(0.1)


def open_tcp_client(host: str, port: int, retry_s: float) -> SocketLink:
    deadline = time.monotonic() + max(0.0, retry_s)
    while True:
        try:
            sock = socket.create_connection((host, port), timeout=1.0)
            return SocketLink(sock, f"tcp client {host}:{port}")
        except OSError as exc:
            if time.monotonic() >= deadline:
                raise SystemExit(
                    f"could not connect to {host}:{port}: {exc}"
                ) from exc
            time.sleep(0.1)


class PtyLink(Link):
    """Virtual UART: hold the PTY master, expose the slave ``/dev/pts/N``."""

    def __init__(self) -> None:
        self._master, self._slave = pty.openpty()
        tty.setraw(self._master)
        tty.setraw(self._slave)
        self.slave_path = os.ttyname(self._slave)
        self.note = f"pty {self.slave_path}"

    def fileno(self) -> Optional[int]:
        return self._master

    def write(self, data: bytes) -> None:
        os.write(self._master, data)

    def read(self, size: int = 256) -> Optional[bytes]:
        try:
            data = os.read(self._master, size)
        except BlockingIOError:
            return b""
        except OSError as exc:
            if exc.errno == errno.EIO:
                return None
            raise
        return data if data else None

    def close(self) -> None:
        for fd in (self._master, self._slave):
            try:
                os.close(fd)
            except OSError:
                pass


class DeviceLink(Link):
    """Real serial device (``/dev/ttyUSB*``) configured for 9600 8N1."""

    def __init__(self, path: str) -> None:
        self._fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        self.note = f"device {path}"
        self._configure()

    def _configure(self) -> None:
        attrs = termios.tcgetattr(self._fd)
        attrs[0] &= ~(
            termios.IGNBRK
            | termios.BRKINT
            | termios.PARMRK
            | termios.ISTRIP
            | termios.INLCR
            | termios.IGNCR
            | termios.ICRNL
            | termios.IXON
        )
        attrs[1] &= ~termios.OPOST
        attrs[2] &= ~(termios.CSIZE | termios.PARENB)
        attrs[2] |= termios.CS8
        attrs[3] &= ~(
            termios.ECHO
            | termios.ECHONL
            | termios.ICANON
            | termios.ISIG
            | termios.IEXTEN
        )
        attrs[4] = termios.B9600
        attrs[5] = termios.B9600
        termios.tcsetattr(self._fd, termios.TCSANOW, attrs)

    def fileno(self) -> Optional[int]:
        return self._fd

    def write(self, data: bytes) -> None:
        os.write(self._fd, data)

    def read(self, size: int = 256) -> Optional[bytes]:
        try:
            data = os.read(self._fd, size)
        except BlockingIOError:
            return b""
        except OSError:
            return None
        return data if data else None

    def close(self) -> None:
        try:
            os.close(self._fd)
        except OSError:
            pass


def open_link(args: argparse.Namespace) -> Link:
    """Construct the transport selected on the command line."""
    if args.device:
        return DeviceLink(args.device)
    if args.pty:
        return PtyLink()
    if args.unix:
        return open_unix_client(args.unix, args.retry)
    if args.tcp:
        host, _, port = args.tcp.rpartition(":")
        if not host or not port.isdigit():
            raise SystemExit(f"--tcp expects HOST:PORT, got {args.tcp!r}")
        return open_tcp_client(host, int(port), args.retry)
    return StdoutLink()


# ---------------------------------------------------------------------------
# Simulator
# ---------------------------------------------------------------------------
class RoasterSimulator:
    """Roaster-side state machine driving the temperature sweep.

    The roaster reports **temperature only** in ``roaster -> controller``
    frames; heat power and fan speed are commands that travel the other way
    (``controller -> roaster``) and are handled by :func:`parse_control_frame`.
    """

    def __init__(
        self,
        *,
        temp_start: float,
        step: float,
        max_temp: float,
        unit: str,
        mode: int,
        state: int,
    ) -> None:
        self.temp = temp_start
        self.step = step
        self.max_temp = max_temp
        self.unit = unit
        self.mode = mode
        self.state = state
        self.tick = 0

    def next_frame(self) -> tuple:
        """Build the next status frame, then advance the temperature by one step.

        Returns ``(frame, temp_value, temp_raw)``.
        """
        temp_value = self.temp
        temp_raw = encode_temp_raw(temp_value, self.unit)
        frame = build_status_frame(
            0,
            0,
            temp_raw=temp_raw,
            mode=self.mode,
            state=self.state,
        )
        self.temp = min(self.temp + self.step, self.max_temp)
        self.tick += 1
        return frame, temp_value, temp_raw


class Logger:
    """Timestamped hex/decoded logging to stderr or a file."""

    def __init__(self, path: Optional[str], quiet: bool = False) -> None:
        self.quiet = quiet
        self._fh = None
        if path:
            self._fh = open(path, "w", encoding="utf-8", buffering=1)
            self._sink = self._fh
        else:
            self._sink = sys.stderr
        self._t0 = time.monotonic()

    def _emit(self, text: str) -> None:
        if self.quiet:
            return
        self._sink.write(f"[{time.monotonic() - self._t0:8.3f}] {text}\n")

    def banner(self, transport: str, detail: str) -> None:
        self._emit(f"simulator started on {transport}: {detail}")

    def status(self, frame: bytes, tick: int, temp_value: float, temp_raw: int, unit: str) -> None:
        shown = f"{temp_value:g} C" if unit == "celsius" else f"{int(temp_value)}"
        self._emit(
            f"TX roaster>ctrl {format_hex(frame)} "
            f"(tick={tick} temp={shown} raw=0x{temp_raw:04X})"
        )

    def control(self, frame: bytes, cmd: ControlFrame) -> None:
        self._emit(f"RX ctrl>roaster {format_hex(frame)} ({cmd.describe()})")

    def info(self, message: str) -> None:
        self._emit(message)

    def close(self) -> None:
        if self._fh is not None:
            self._fh.close()


class CsvLogger:
    """Record every value the controller receives from the roaster to a CSV.

    One row is written per **roaster -> controller** status frame (the values
    the ESP32 receives), with both a monotonic elapsed time and a wall-clock
    timestamp so the trace can be aligned with other logs.
    """

    COLUMNS = (
        "elapsed_s",
        "wall_time",
        "tick",
        "temp_c",
        "temp_raw",
        "heat",
        "fan",
        "mode",
        "state",
    )

    def __init__(self, path: str) -> None:
        # newline="" keeps the csv module's line endings intact; buffering=1
        # flushes after every row so the file is readable while the sim runs.
        self._fh = open(path, "w", encoding="utf-8", newline="", buffering=1)
        self._writer = csv.writer(self._fh)
        self._writer.writerow(self.COLUMNS)
        self._t0 = time.monotonic()

    def status(
        self,
        frame: bytes,
        tick: int,
        temp_value: float,
        temp_raw: int,
        unit: str,
    ) -> None:
        """Append one status frame to the CSV."""
        self._writer.writerow([
            f"{time.monotonic() - self._t0:.3f}",
            datetime.now().isoformat(timespec="milliseconds"),
            tick,
            f"{temp_value:g}" if unit == "celsius" else int(temp_value),
            f"0x{temp_raw:04X}",
            frame[HEAT_BYTE],
            frame[FAN_BYTE],
            f"0x{frame[MODE_BYTE]:02X}",
            f"0x{frame[STATE_BYTE]:02X}",
        ])
        self._fh.flush()

    def close(self) -> None:
        if self._fh is not None and not self._fh.closed:
            self._fh.close()


def run(args: argparse.Namespace) -> int:
    """Main loop: emit temperature status frames, parse incoming control frames."""
    logger = Logger(args.log, quiet=args.quiet)
    csv_logger = CsvLogger(args.csv) if args.csv else None
    link = open_link(args)

    max_temp = args.max_temp
    if max_temp is None:
        max_temp = 300 if args.temp_unit == "celsius" else ADC_MAX

    sim = RoasterSimulator(
        temp_start=args.temp_start,
        step=args.step,
        max_temp=max_temp,
        unit=args.temp_unit,
        mode=args.mode,
        state=args.state,
    )
    parser = FrameParser()

    if isinstance(link, PtyLink):
        # Let a QEMU wrapper capture the slave path from stdout.
        print(link.slave_path, flush=True)
    logger.banner(type(link).__name__, link.note)

    selector = selectors.DefaultSelector()
    readable = link.fileno() is not None
    if readable:
        selector.register(link.fileno(), selectors.EVENT_READ)

    emitted = 0
    next_emit = time.monotonic()
    stop = False
    try:
        while not stop:
            now = time.monotonic()
            if now >= next_emit:
                frame, temp_value, temp_raw = sim.next_frame()
                link.write(frame)
                logger.status(frame, sim.tick, temp_value, temp_raw, sim.unit)
                if csv_logger is not None:
                    csv_logger.status(
                        frame, sim.tick, temp_value, temp_raw, sim.unit
                    )
                emitted += 1
                if args.ticks and emitted >= args.ticks:
                    break
                next_emit += args.interval
                if next_emit <= now:  # fell behind; do not burst
                    next_emit = now + args.interval
                continue

            timeout = max(0.0, next_emit - time.monotonic())
            if readable:
                for _key, _mask in selector.select(timeout):
                    data = link.read()
                    if data is None:
                        stop = True
                        break
                    if not data:
                        continue
                    for raw in parser.feed(data):
                        cmd = parse_control_frame(raw)
                        if cmd is not None:
                            logger.control(raw, cmd)
            else:
                time.sleep(timeout)
    except KeyboardInterrupt:
        logger.info("interrupted")
    finally:
        selector.close()
        link.close()
        logger.close()
        if csv_logger is not None:
            csv_logger.close()

    return 0




def _hex_int(text: str) -> int:
    """argparse type: accept decimal or ``0x``-prefixed hex."""
    return int(text, 0)


def build_parser() -> argparse.ArgumentParser:
    """Construct the command-line parser."""
    parser = argparse.ArgumentParser(
        description="Cubean roaster UART simulator (roaster -> controller status "
        "frames + controller -> roaster command parser).",
    )

    transport = parser.add_argument_group("transport")
    transport.add_argument("--unix", metavar="PATH",
                           help="connect to a QEMU serial unix socket (client)")
    transport.add_argument("--tcp", metavar="HOST:PORT",
                           help="connect to a QEMU serial TCP chardev (client)")
    transport.add_argument("--device", metavar="PATH",
                           help="talk to a real serial device (9600 8N1)")
    transport.add_argument("--pty", action="store_true",
                           help="create a virtual UART (pty), print its /dev/pts/N path")
    transport.add_argument("--stdout", action="store_true",
                           help="stream raw frames to stdout (default; write-only)")
    transport.add_argument("--retry", type=float, default=600.0, metavar="SECONDS",
                           help="how long to retry --unix/--tcp (default 600)")

    sim = parser.add_argument_group("simulation")
    sim.add_argument("--temp-start", type=_hex_int, default=0x08, metavar="N",
                     help="initial temperature value (default 0x08)")
    sim.add_argument("--step", type=_hex_int, default=0x02, metavar="N",
                     help="temperature increment per tick (default 2)")
    sim.add_argument("--max-temp", type=_hex_int, default=None, metavar="N",
                     help="temperature clamp (default 0x0FFF for raw, 300 for celsius)")
    sim.add_argument("--temp-unit", choices=("raw", "celsius"), default="celsius",
                     help="temperature domain: celsius (default) or raw 12-bit ADC code")
    sim.add_argument("--mode", type=_hex_int, default=DEFAULT_MODE, metavar="N",
                     help="status frame mode byte (default 0x02)")
    sim.add_argument("--state", type=_hex_int, default=DEFAULT_STATE, metavar="N",
                     help="status frame family|state byte (default 0x25)")
    sim.add_argument("--interval", type=float, default=0.2, metavar="SECONDS",
                     help="transmit interval (default 0.2 = 200 ms)")
    sim.add_argument("--ticks", type=int, default=300, metavar="N",
                     help="frames to send, 0 = forever (default 300 = 60 s)")

    parser.add_argument("--log", metavar="PATH",
                        help="write the frame log to PATH instead of stderr")
    parser.add_argument("--csv", metavar="PATH",
                        help="write the values the controller receives "
                        "(status frames) to PATH as CSV")
    parser.add_argument("--quiet", action="store_true", help="suppress the frame log")
    return parser


def main(argv: Optional[list] = None) -> int:
    """CLI entry point."""
    args = build_parser().parse_args(argv)
    if sum(bool(x) for x in (args.unix, args.tcp, args.device, args.pty, args.stdout)) > 1:
        raise SystemExit("choose at most one of --unix/--tcp/--device/--pty/--stdout")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
