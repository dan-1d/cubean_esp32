#!/usr/bin/env python3
"""Artisan Scope BLE-to-serial bridge.

Exposes the Cubean ESP32's TC4/HiBean stream (Nordic UART Service, BLE) as a
serial device that Artisan Scope can open in TC4 mode. The ESP32 already speaks
the Artisan-compatible TC4 ASCII dialect, so this tool is a bidirectional
transport bridge, not a re-encoder:

    BLE NUS TX (notify, "0,-1.0,BT,heat,fan\\r\\n")  -> virtual serial port
    Artisan serial ("READ\\n", "OT1;50\\n", ...)      -> BLE NUS RX (write)

Protocol references:
  * components/cubean_tc4_protocol/include/tc4_protocol.hpp (this repo)
  * TC4-shield .../aArtisan/commands.txt (the Artisan TC4 command grammar)

Serial endpoints:
  * Linux/macOS: a pseudo-terminal is created automatically; the slave path
    (e.g. ``/dev/pts/7``) plus a stable symlink (default ``/tmp/artisan_tc4``)
    are announced for Artisan to select.
  * Windows: a *virtual COM port pair* (created with a virtual serial port
    program such as SerialTool or Virtual Serial Port Driver) is required,
    because user-mode Python cannot create a COM port. The bridge
    auto-detects a single pair and opens one end; Artisan uses the other. Only
    the Python standard library, bleak and pyserial are used.

Run with no arguments for the common case:
    python3 z_deprecated_artisan_ble_bridge.py
"""

from __future__ import annotations

import argparse
import asyncio
import errno
import os
import re
import select
import signal
import sys
import tempfile
import threading
import time
from typing import Optional

# ---------------------------------------------------------------------------
# Protocol / transport constants
# ---------------------------------------------------------------------------
NUS_SERVICE_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  # central -> ESP32 (write)
NUS_TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  # ESP32 -> central (notify)

DEFAULT_DEVICE_NAME = "CUBEAN_ESP32"
DEFAULT_BAUD = 115200
DEFAULT_LINK_NAME = "artisan_tc4"

SCAN_TIMEOUT_S = 8.0
RECONNECT_DELAY_S = 3.0
READ_TIMEOUT_S = 0.2
MAX_COMMAND_LINE = 512

# Dummy-mode replies (mirror tc4_protocol.cpp).
DUMMY_TEMP_C = 25.0
DUMMY_CHANNELS = b"# Active channels set to 2100\r\n"


def dummy_status(corf: str) -> bytes:
    """Render the TC4 status line for the selected temperature scale.

    Mirrors format_status() in this repo (and the ARDUINOTC4 / community HiBean
    firmware convention): the reply is "0,<ET>,<BT>,<heat>,<fan>", one decimal
    place. TC4 channel 1 (second comma field) is ET and channel 2 (third) is BT;
    there is no ET probe, so ET is the -1.0 sentinel and is not unit-converted.
    """
    temperature = DUMMY_TEMP_C * 1.8 + 32.0 if corf == "F" else DUMMY_TEMP_C
    return f"0,-1.0,{temperature:.1f},0,0\r\n".encode("ascii")


class BridgeError(Exception):
    """Fatal, user-actionable configuration error."""


# ---------------------------------------------------------------------------
# Logging
# ---------------------------------------------------------------------------
class Logger:
    """Timestamped logging to stderr or a file (stdout carries only the port)."""

    def __init__(self, path: Optional[str] = None, quiet: bool = False, verbose: bool = False) -> None:
        self._quiet = quiet
        self._verbose = verbose
        self._fh = None
        self._sink = sys.stderr
        if path:
            self._fh = open(path, "a", encoding="utf-8", buffering=1)
            self._sink = self._fh
        self._t0 = time.monotonic()

    def _emit(self, level: str, message: str) -> None:
        if self._quiet and level not in ("WARN", "ERROR"):
            return
        if level == "DEBUG" and not self._verbose:
            return
        line = f"[{time.monotonic() - self._t0:8.3f}] {level:<5s} z_deprecated_artisan_ble_bridge: {message}\n"
        try:
            self._sink.write(line)
            self._sink.flush()
        except (OSError, ValueError):
            pass

    def debug(self, message: str) -> None:
        self._emit("DEBUG", message)

    def info(self, message: str) -> None:
        self._emit("INFO", message)

    def warn(self, message: str) -> None:
        self._emit("WARN", message)

    def error(self, message: str) -> None:
        self._emit("ERROR", message)

    def close(self) -> None:
        if self._fh is not None and not self._fh.closed:
            self._fh.close()

# ---------------------------------------------------------------------------
# Serial endpoints (blocking read/write; the pump thread consumes read())
# ---------------------------------------------------------------------------
class SerialEndpoint:
    """A blocking serial byte link."""

    name = "serial"

    def read(self, size: int = 512) -> Optional[bytes]:
        """Return bytes, ``b""`` when idle, or ``None`` when the link is gone."""
        raise NotImplementedError

    def write(self, data: bytes) -> None:
        raise NotImplementedError

    def close(self) -> None:
        raise NotImplementedError


class PosixPtyEndpoint(SerialEndpoint):
    """Virtual serial port backed by a PTY.

    Holds the master side and exposes the slave ``/dev/pts/N`` (also symlinked
    to a stable path) for Artisan. The master is non-blocking so a slow or
    absent Artisan reader can never stall the BLE event loop; stale chunks are
    simply dropped (Artisan polls with READ, so it always gets fresh data).
    """

    def __init__(self, link_path: Optional[str]) -> None:
        import fcntl
        import pty
        import tty

        self._master, self._slave = pty.openpty()
        tty.setraw(self._master)
        tty.setraw(self._slave)
        self.slave_path = os.ttyname(self._slave)
        flags = fcntl.fcntl(self._master, fcntl.F_GETFL)
        fcntl.fcntl(self._master, fcntl.F_SETFL, flags | os.O_NONBLOCK)

        self._closed = False
        self._link_path = link_path
        self._link_created = False
        self.link_error: Optional[str] = None
        if link_path:
            self._make_link(link_path)
        self.name = f"pty {self.slave_path}"

    def _make_link(self, path: str) -> None:
        try:
            if os.path.islink(path):
                os.unlink(path)
            elif os.path.exists(path):
                self.link_error = f"{path} exists and is not a symlink; not replacing it"
                return
            os.symlink(self.slave_path, path)
            self._link_created = True
        except OSError as exc:
            self.link_error = f"could not create symlink {path}: {exc}"

    def read(self, size: int = 512) -> Optional[bytes]:
        if self._closed:
            return None
        try:
            ready, _, _ = select.select([self._master], [], [], READ_TIMEOUT_S)
        except (OSError, ValueError):
            return None
        if not ready:
            return b""
        try:
            return os.read(self._master, size)
        except BlockingIOError:
            return b""
        except OSError as exc:
            return None if exc.errno == errno.EIO else b""

    def write(self, data: bytes) -> None:
        if self._closed:
            return
        try:
            os.write(self._master, data)
        except (BlockingIOError, OSError):
            pass  # Artisan is not reading; drop the chunk rather than block.

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        for fd in (self._master, self._slave):
            try:
                os.close(fd)
            except OSError:
                pass
        if self._link_created and self._link_path:
            try:
                os.unlink(self._link_path)
            except OSError:
                pass


class PySerialEndpoint(SerialEndpoint):
    """pyserial-backed endpoint (Windows COM ports, real /dev/tty* devices)."""

    def __init__(self, port: str, baud: int) -> None:
        try:
            import serial  # type: ignore
        except ImportError as exc:  # pragma: no cover - depends on environment
            raise BridgeError("pyserial is required for --serial: pip install -r requirements.txt") from exc
        try:
            self._serial = serial.Serial(port=port, baudrate=baud, timeout=READ_TIMEOUT_S, write_timeout=0.5)
        except Exception as exc:  # noqa: BLE001 - surface a clear, actionable error
            raise BridgeError(
                f"could not open serial port {port}: {exc}. On Windows this must be the bridge's end "
                "of a virtual COM port pair; the other end is opened by Artisan."
            ) from exc
        self._closed = False
        self.name = port

    def read(self, size: int = 512) -> Optional[bytes]:
        if self._closed:
            return None
        try:
            return self._serial.read(size)
        except (OSError, ValueError):
            return None

    def write(self, data: bytes) -> None:
        if self._closed:
            return
        try:
            self._serial.write(data)
        except (OSError, ValueError):
            pass

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            self._serial.close()
        except (OSError, ValueError):
            pass


# ---------------------------------------------------------------------------
# Serial pump (background reader -> asyncio queue)
# ---------------------------------------------------------------------------
class SerialPump:
    """Reads the serial endpoint in a thread and feeds an asyncio queue.

    bleak and the bridge run on the asyncio event loop; pyserial/PTY reads are
    blocking, so a daemon thread performs them and hands chunks over with
    ``call_soon_threadsafe``.
    """

    def __init__(self, endpoint: SerialEndpoint, loop: asyncio.AbstractEventLoop, logger: Logger) -> None:
        self.endpoint = endpoint
        self.queue: asyncio.Queue[bytes] = asyncio.Queue()
        self._loop = loop
        self._logger = logger
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name="artisan-serial", daemon=True)

    def start(self) -> None:
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            data = self.endpoint.read(512)
            if data is None:
                break
            if not data:
                continue
            try:
                self._loop.call_soon_threadsafe(self.queue.put_nowait, data)
            except RuntimeError:
                break  # event loop already closed

    def drain(self) -> None:
        while True:
            try:
                self.queue.get_nowait()
            except asyncio.QueueEmpty:
                return

    def close(self) -> None:
        self._stop.set()
        self.endpoint.close()
        if self._thread.is_alive():
            self._thread.join(timeout=1.0)


def split_lines(buffer: bytearray) -> list[bytes]:
    """Pop complete CR/LF-terminated lines from ``buffer`` (mutates it)."""
    lines: list[bytes] = []
    while True:
        index = -1
        for i, byte in enumerate(buffer):
            if byte in (0x0A, 0x0D):
                index = i
                break
        if index < 0:
            return lines
        line = bytes(buffer[:index])
        del buffer[: index + 1]
        if line:
            lines.append(line)


# ---------------------------------------------------------------------------
# Endpoint selection (PTY on POSIX, free COM pair on Windows, --serial override)
# ---------------------------------------------------------------------------
def _com_number(device: str) -> int:
    match = re.search(r"(\d+)$", device or "")
    return int(match.group(1)) if match else 0


# Windows virtual COM port pair detection. Virtual serial port programs
# (SerialTool, Virtual Serial Port Driver, ...) register both ends of a pair as
# root-enumerated COM ports, so they lack a hardware bus ID (USB VID:PID, ACPI,
# PCI, ...). Friendly names differ between drivers, so match a few keywords
# first and fall back to "no hardware bus ID".
VIRTUAL_PORT_MARKERS = (
    "virtual",
    "serialtool",
    "vspd",
    "vspe",
    "eltima",
    "emulat",
    "null modem",
    "loopback",
)
HARDWARE_PORT_MARKERS = (
    "vid:pid",
    "usb",
    "acpi",
    "pci",
    "bthenum",
    "ftdibus",
    "ftdi",
    "silab",
    "prolific",
    "wch",
)


def _port_field(port: object, field: str) -> str:
    return str(getattr(port, field, "") or "")


def _port_text(port: object) -> str:
    fields = ("device", "description", "hwid", "manufacturer", "product")
    return " ".join(_port_field(port, field) for field in fields).lower()


def _com_ports() -> list:
    try:
        from serial.tools import list_ports  # type: ignore
    except ImportError as exc:  # pragma: no cover
        raise BridgeError("pyserial is required to detect COM ports: pip install -r requirements.txt") from exc

    return list(list_ports.comports())


def _is_virtual_port(port: object) -> bool:
    """True if the port looks like one end of a virtual serial pair."""
    if os.name != "nt":
        return False
    if any(marker in _port_text(port) for marker in VIRTUAL_PORT_MARKERS):
        return True
    hwid = _port_field(port, "hwid").lower()
    return bool(hwid) and not any(marker in hwid for marker in HARDWARE_PORT_MARKERS)


def _virtual_com_devices() -> list[str]:
    return [port.device for port in _com_ports() if _is_virtual_port(port)]


def _shared_description_pairs() -> list[tuple[str, str]]:
    """Pairs of ports that share an identical description but are not virtual.

    Some drivers leave no recognizable text in description/hwid; their pair
    ends still share the same friendly name (and neither has a hardware bus
    ID), so treat such identical twins as a pair.
    """
    groups: dict[str, list[str]] = {}
    for port in _com_ports():
        hwid = _port_field(port, "hwid").lower()
        if any(marker in hwid for marker in HARDWARE_PORT_MARKERS):
            continue
        description = _port_field(port, "description").strip().lower()
        if not description:
            continue
        groups.setdefault(description, []).append(port.device)
    return [tuple(sorted(devices, key=_com_number)) for devices in groups.values() if len(devices) == 2]  # type: ignore[misc]


def describe_com_ports() -> str:
    """Human-readable COM port inventory (device, description, hwid, guess)."""
    try:
        ports = _com_ports()
    except BridgeError as exc:
        return str(exc)
    rows = [
        (
            _com_number(_port_field(port, "device")),
            _port_field(port, "device"),
            _port_field(port, "description"),
            "virtual" if _is_virtual_port(port) else "hardware",
            _port_field(port, "hwid"),
        )
        for port in ports
    ]
    if not rows:
        return "No serial ports found."
    rows.sort()
    return "\n".join(f"  {device}: {description} [{kind}] hwid={hwid}" for _, device, description, kind, hwid in rows)


def auto_com_pair() -> Optional[tuple[str, str]]:
    """Return ``(bridge_port, artisan_port)`` for a single virtual COM port pair."""
    devices = sorted(_virtual_com_devices(), key=_com_number)
    if len(devices) == 2:
        return devices[0], devices[1]
    if len(devices) > 2:
        return None
    pairs = _shared_description_pairs()
    if len(pairs) == 1:
        return pairs[0]
    return None


def sibling_com_port(port: str) -> Optional[str]:
    """Given one end of a virtual COM port pair, return the other end (if detectable)."""
    pair = auto_com_pair()
    if pair is None:
        return None
    upper = port.upper()
    if pair[0].upper() == upper:
        return pair[1]
    if pair[1].upper() == upper:
        return pair[0]
    return None


def windows_pair_error() -> BridgeError:
    devices = _virtual_com_devices()
    detail = f" Detected virtual COM ports: {', '.join(devices)}." if devices else ""
    return BridgeError(
        "no single virtual COM port pair found."
        f"{detail}\nDetected COM ports:\n{describe_com_ports()}\n"
        "Install a virtual serial port program (SerialTool: "
        "https://www.serialtool.com/_en/download.php or Virtual Serial Port "
        "Driver: https://www.virtual-serial-port.org/user-guides/standard/installation.html), "
        "create a connected pair (e.g. COM10 <-> COM11), then re-run; "
        "or pass --serial COMx for the bridge's end of the pair "
        "(--list-ports shows what Windows reports)."
    )


def make_endpoint(args: argparse.Namespace, logger: Logger) -> tuple[SerialEndpoint, str, str]:
    """Create the serial endpoint and return (endpoint, bridge_desc, artisan_port)."""
    if args.serial:
        port = args.serial
        endpoint = PySerialEndpoint(port, args.baud)
        if os.name == "nt":
            sibling = sibling_com_port(port)
            artisan = sibling or f"the other end of the pair with {port}"
        else:
            artisan = f"the other end of the pair with {port}"
        return endpoint, port, artisan

    if os.name == "nt":
        pair = auto_com_pair()
        if pair is None:
            raise windows_pair_error()
        bridge_port, artisan_port = pair
        endpoint = PySerialEndpoint(bridge_port, args.baud)
        return endpoint, bridge_port, artisan_port

    link_path: Optional[str] = None
    if not args.no_link:
        link_path = args.link or os.path.join(tempfile.gettempdir(), DEFAULT_LINK_NAME)
    endpoint = PosixPtyEndpoint(link_path)
    if endpoint.link_error:
        logger.warn(endpoint.link_error)
    artisan = link_path if endpoint._link_created else endpoint.slave_path
    return endpoint, "PTY master (internal)", artisan


# ---------------------------------------------------------------------------
# BLE discovery / listing
# ---------------------------------------------------------------------------
def require_bleak() -> None:
    try:
        import bleak  # noqa: F401  # type: ignore
    except ImportError as exc:
        raise BridgeError("bleak is required for BLE operation: pip install -r requirements.txt") from exc


def _adv_names(device: object, adv: object) -> set[str]:
    names: set[str] = set()
    for value in (getattr(device, "name", None), getattr(adv, "local_name", None)):
        if value:
            names.add(str(value))
    return names


def _adv_services(adv: object) -> list[str]:
    return [str(uuid).lower() for uuid in (getattr(adv, "service_uuids", None) or [])]


def _adv_rssi(device: object, adv: object) -> int:
    for value in (getattr(adv, "rssi", None), getattr(device, "rssi", None)):
        if isinstance(value, int):
            return value
    return -999


def _iter_adv(found: object):
    for address, value in found.items():  # type: ignore[attr-defined]
        if isinstance(value, tuple) and len(value) == 2:
            yield address, value[0], value[1]
        else:
            yield address, value, None


async def list_devices(args: argparse.Namespace) -> None:
    from bleak import BleakScanner  # type: ignore

    found = await BleakScanner.discover(timeout=args.scan_timeout, return_adv=True)
    rows = []
    for address, device, adv in _iter_adv(found):
        names = sorted(_adv_names(device, adv))
        name = names[0] if names else "(unnamed)"
        services = _adv_services(adv)
        rows.append((_adv_rssi(device, adv), address, name, services))
    rows.sort(key=lambda row: -row[0])
    if not rows:
        print("No BLE devices found.", flush=True)
        return
    print(f"{'RSSI':>5}  {'ADDRESS':<17}  NAME", flush=True)
    for rssi, address, name, services in rows:
        tag = " [NUS]" if NUS_SERVICE_UUID in services else ""
        print(f"{rssi:>5}  {address:<17}  {name}{tag}", flush=True)
        if args.verbose and services:
            print(f"       services: {', '.join(services)}", flush=True)


async def discover_device(args: argparse.Namespace, logger: Logger):
    from bleak import BleakScanner  # type: ignore

    target = args.target
    logger.info(f"scanning for {target or DEFAULT_DEVICE_NAME + ' / NUS service'}")
    found = await BleakScanner.discover(timeout=args.scan_timeout, return_adv=True)

    candidates = []
    for address, device, adv in _iter_adv(found):
        names = _adv_names(device, adv)
        services = _adv_services(adv)
        if target:
            want = target.lower()
            matched = address.lower() == want or any(
                name.lower() == want or name.lower().startswith(want) for name in names
            )
        else:
            matched = any(name.lower().startswith(DEFAULT_DEVICE_NAME.lower()) for name in names) or (
                NUS_SERVICE_UUID in services
            )
        if matched:
            candidates.append((_adv_rssi(device, adv), address, device, names))

    if not candidates:
        raise BridgeError(
            f"no matching BLE device found for {target!r}. Use --list to see nearby devices "
            "and pass a name or address if needed."
        )
    candidates.sort(key=lambda row: -row[0])
    rssi, address, device, names = candidates[0]
    display = ", ".join(sorted(names)) or "(unnamed)"
    logger.info(f"found {display} ({address}, RSSI {rssi})")
    return device


# ---------------------------------------------------------------------------
# Bridge loops
# ---------------------------------------------------------------------------
def _has_characteristic(client, uuid: str) -> bool:
    try:
        if client.services.get_characteristic(uuid) is not None:
            return True
    except Exception:  # noqa: BLE001 - bleak API varies slightly between versions
        pass
    try:
        for service in client.services:
            for characteristic in service.characteristics:
                if characteristic.uuid.lower() == uuid.lower():
                    return True
    except Exception:  # noqa: BLE001
        return False
    return False


async def _send_command(client, line: bytes, logger: Logger) -> None:
    payload = line + b"\n"
    try:
        await client.write_gatt_char(NUS_RX_UUID, payload, response=False)
        logger.debug(f"serial->BLE {payload!r}")
    except Exception as exc:  # noqa: BLE001 - a failed write must not kill the bridge
        logger.warn(f"BLE write failed: {exc}")


async def _forward(client, pump: SerialPump, logger: Logger) -> None:
    """Relay until the BLE link drops (then the caller reconnects)."""
    loop = asyncio.get_running_loop()
    ble_queue: asyncio.Queue[bytes] = asyncio.Queue()

    def on_notify(_sender, data: bytearray) -> None:
        try:
            loop.call_soon_threadsafe(ble_queue.put_nowait, bytes(data))
        except RuntimeError:
            pass

    await client.start_notify(NUS_TX_UUID, on_notify)
    pump.drain()

    async def ble_to_serial() -> None:
        while True:
            chunk = await ble_queue.get()
            pump.endpoint.write(chunk)
            logger.debug(f"BLE->serial {chunk!r}")

    async def serial_to_ble() -> None:
        buffer = bytearray()
        while True:
            buffer.extend(await pump.queue.get())
            for line in split_lines(buffer):
                await _send_command(client, line, logger)
            if len(buffer) > MAX_COMMAND_LINE:
                # No terminator in sight; forward what we have and resync.
                await _send_command(client, bytes(buffer), logger)
                buffer.clear()

    async def monitor() -> None:
        while client.is_connected:
            await asyncio.sleep(0.5)
        logger.warn("BLE link disconnected")

    tasks = [asyncio.create_task(coro) for coro in (ble_to_serial(), serial_to_ble(), monitor())]
    done: set[asyncio.Task] = set()
    pending: set[asyncio.Task] = set(tasks)
    try:
        done, pending = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
    finally:
        for task in pending:
            task.cancel()
        await asyncio.gather(*pending, return_exceptions=True)
    for task in done:
        if not task.cancelled() and task.exception() is not None:
            raise task.exception()  # type: ignore[misc]


async def ble_bridge(args: argparse.Namespace, pump: SerialPump, logger: Logger) -> None:
    from bleak import BleakClient  # type: ignore

    while True:
        client = None
        try:
            device = await discover_device(args, logger)
            client = BleakClient(device)
            logger.info("connecting...")
            await client.connect()
            if not _has_characteristic(client, NUS_TX_UUID) or not _has_characteristic(client, NUS_RX_UUID):
                raise BridgeError("connected device does not expose the Nordic UART Service")
            logger.info("connected; bridging BLE <-> serial")
            await _forward(client, pump, logger)
        except asyncio.CancelledError:
            raise
        except BridgeError as exc:
            logger.error(str(exc))
        except Exception as exc:  # noqa: BLE001 - reconnect on any BLE error
            logger.warn(f"BLE error: {exc}")
        finally:
            if client is not None and client.is_connected:
                try:
                    await client.disconnect()
                except Exception:  # noqa: BLE001
                    pass
        logger.info(f"reconnecting in {args.retry:.1f}s")
        await asyncio.sleep(args.retry)


async def dummy_bridge(pump: SerialPump, logger: Logger) -> None:
    """Answer Artisan locally so the serial side can be tested without hardware.

    Implements the same TC4 handshake and temperature-scale behaviour as the
    sketch / firmware: ``CHAN`` returns the channel handshake, ``UNITS;<C|F>``
    selects the scale, and ``READ`` reports the dummy temperature in it.
    """
    logger.info("dummy mode: answering CHAN/UNITS/READ locally")
    buffer = bytearray()
    corf = "C"
    while True:
        buffer.extend(await pump.queue.get())
        for line in split_lines(buffer):
            command = line.strip().upper()
            if not command:
                continue
            if command.startswith(b"READ"):
                pump.endpoint.write(dummy_status(corf))
            elif command.startswith(b"CHAN"):
                pump.endpoint.write(DUMMY_CHANNELS)
            elif command.startswith(b"UNITS"):
                parts = command.split(b";", 1)
                if len(parts) == 2 and parts[1]:
                    corf = "F" if parts[1][:1] == b"F" else "C"
            logger.debug(f"dummy <- {line!r}")


async def run_async(args: argparse.Namespace, endpoint: SerialEndpoint, logger: Logger) -> None:
    loop = asyncio.get_running_loop()
    pump = SerialPump(endpoint, loop, logger)
    pump.start()
    try:
        if args.dummy:
            await dummy_bridge(pump, logger)
        else:
            await ble_bridge(args, pump, logger)
    finally:
        pump.close()


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="z_deprecated_artisan_ble_bridge",
        description="Bridge the Cubean ESP32 (TC4/HiBean over BLE NUS) to a serial "
        "port that Artisan Scope can open in TC4 mode.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument(
        "target",
        nargs="?",
        metavar="TARGET",
        help=f"BLE device name or address (default: auto-discover {DEFAULT_DEVICE_NAME} or the NUS service)",
    )
    parser.add_argument("--list", action="store_true", help="list nearby BLE devices and exit")
    parser.add_argument(
        "--list-ports",
        action="store_true",
        help="list serial ports with description/hwid and virtual-port detection, then exit",
    )
    parser.add_argument(
        "--serial",
        metavar="PORT",
        help="use an existing serial port (Windows COMx, POSIX /dev/tty*) instead of auto-creating one",
    )
    parser.add_argument("--dummy", action="store_true", help="no BLE; answer READ/CHAN locally for testing")
    link_group = parser.add_mutually_exclusive_group()
    link_group.add_argument(
        "--link",
        metavar="PATH",
        help="POSIX: symlink to the created PTY (default: <tmp>/artisan_tc4)",
    )
    link_group.add_argument("--no-link", action="store_true", help="POSIX: do not create a symlink")
    parser.add_argument("--log", metavar="FILE", help="append the log to FILE instead of stderr")
    parser.add_argument("-v", "--verbose", action="store_true", help="verbose (debug) logging")
    parser.add_argument("-q", "--quiet", action="store_true", help="suppress informational logging")

    advanced = parser.add_argument_group("advanced")
    advanced.add_argument("--baud", type=int, default=DEFAULT_BAUD, help="baud rate for --serial")
    advanced.add_argument(
        "--scan-timeout", type=float, default=SCAN_TIMEOUT_S, metavar="SECONDS", help="BLE scan timeout"
    )
    advanced.add_argument(
        "--retry", type=float, default=RECONNECT_DELAY_S, metavar="SECONDS", help="BLE reconnect delay"
    )
    return parser


def main(argv: Optional[list] = None) -> int:
    args = build_parser().parse_args(argv)
    logger = Logger(args.log, quiet=args.quiet, verbose=args.verbose)
    try:
        if args.list:
            require_bleak()
            asyncio.run(list_devices(args))
            return 0
        if args.list_ports:
            print(describe_com_ports(), flush=True)
            return 0
        if not args.dummy:
            require_bleak()
        endpoint, bridge_port, artisan_port = make_endpoint(args, logger)
    except BridgeError as exc:
        logger.error(str(exc))
        logger.close()
        return 2

    logger.info(f"bridge port: {bridge_port}")
    print(f"Artisan serial port: {artisan_port}", flush=True)

    def _on_signal(_signum, _frame):
        raise KeyboardInterrupt

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(sig, _on_signal)
        except (OSError, ValueError):
            pass

    try:
        asyncio.run(run_async(args, endpoint, logger))
    except KeyboardInterrupt:
        logger.info("interrupted")
    finally:
        endpoint.close()
        logger.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

