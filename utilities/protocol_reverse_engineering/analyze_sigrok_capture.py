#!/usr/bin/env python3
"""Reverse-engineer Cubean roaster logic captures recorded with SigRok.

SigRok v2 ``.sr`` files are ZIP archives holding ``version`` (``2``),
``metadata`` (sigrok session text) and one or more raw ``logic-1-N`` sample
blobs.  Each sample is ``unitsize`` bytes (1 here) with one bit per digital
probe, so the roaster's 9600 8N1 UART traffic can be recovered from the
oversampled waveform of probes D0/D1.

The tool:

1. reads the capture, validates the metadata sample rate against the waveform
   (and auto-detects the bit period, since captures can use different sample
   rates for the same 9600 baud link),
2. filters 1-sample glitches, decodes the UART start/data/stop bits and
   assembles the 11-byte ``FE EF .. .. .. .. .. .. AA 55 CHECK`` transactions,
3. validates ``sum(frame[0..9]) & 0xFF`` and classifies the two directions
   (panel/controller -> HW control vs roaster -> controller),
4. decodes every documented field and the undocumented status byte ``[6]``,
   decodes temperature with the LOW/HIGH curves from
   ``components/cubean_metric_handler/src/cubean_metric_handler.cpp`` using the
   panel's family nibble (and an automatic fallback), and
5. writes a Markdown report, a per-frame CSV and a JSON summary.

The questions this analysis is meant to answer are:

* the temperature format (raw code, curve families, family switching),
* the meaning of ``state`` and the ``[6]`` mode/drum byte, and
* whether a door-open/drop value exists in the protocol.

Usage:

    python3 analyze_sigrok_capture.py                    # bundled capture folder
    python3 analyze_sigrok_capture.py capture.sr --report out.md --csv frames.csv
    python3 analyze_sigrok_capture.py --self-test

Only the Python standard library is used.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
import statistics
import sys
import zipfile
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable, Optional, Sequence

# ---------------------------------------------------------------------------
# Protocol constants (authoritative: docs/cubean_wire_protocol.md and
# components/cubean_uart_interface/include/cubean_protocol.hpp)
# ---------------------------------------------------------------------------
H1 = 0xFE
H2 = 0xEF
MARKER_A = 0xAA
MARKER_B = 0x55
FRAME_LEN = 11
CHECKSUM_INDEX = 10
CHECKSUM_SPAN = 10

FILTER_BYTE = 2
HEAT_BYTE = 4
FAN_BYTE = 5
MODE_BYTE = 6
STATE_BYTE = 7
TEMP_MSB_BYTE = 2
TEMP_LSB_BYTE = 3

ADC_MAX = 4095
HEAT_FAN_MAX = 100
PROTOCOL_BAUD = 9600

# Temperature curves (cubean_metric_handler.cpp).
LOW_A, LOW_B, LOW_C = 74.49, -24.65, -0.24
HIGH_SLOPE, HIGH_OFFSET = 0.00063224, 1.4507
HIGH_GAIN, HIGH_INTERCEPT = 66.198, 162.93
HIGH_POLY_A, HIGH_POLY_B, HIGH_POLY_C = 171.917, -38.975, 0.536
LOW_ONLY_MIN_RAW = 3820
HIGH_ONLY_MAX_RAW = 1800

# RoasterState low nibble / temperature family high nibble.
STATE_NAMES = {
    0x0: "Idle",
    0x5: "Active",
    0x6: "ActiveCoolingAuto",
    0x8: "BeanCoolingLowTemp",
    0xE: "BeanCoolingHighTemp",
}
FAMILY_NAMES = {0x00: "LOW", 0x20: "LOW", 0x60: "LOW", 0x30: "HIGH", 0x70: "HIGH"}

MODE_NAMES = {
    0x00: "stopped / idle",
    0x01: "cooling",
    0x02: "roast / running",
}

DEFAULT_CAPTURE_DIR = Path(__file__).resolve().parent / "cubean_roaster_engineering"
DEFAULT_ANALYSIS_DIR = Path(__file__).resolve().parent / "analysis"
# ---------------------------------------------------------------------------
# SigRok capture reader
# ---------------------------------------------------------------------------
_RATE_RE = re.compile(r"^\s*([0-9]+(?:\.[0-9]+)?)\s*([kKmMgG]?)\s*[hH][zZ]")


def parse_rate(text: str) -> Optional[float]:
    """Parse ``20 kHz`` / ``1 MHz`` into Hz."""
    match = _RATE_RE.match(text)
    if not match:
        return None
    value = float(match.group(1))
    prefix = match.group(2).lower()
    return value * {"": 1.0, "k": 1e3, "m": 1e6, "g": 1e9}[prefix]


@dataclass
class SigrokMetadata:
    samplerate: Optional[float]
    unitsize: int
    probes: list
    capturefile: str
    version: str
    raw: dict

    def describe(self) -> str:
        rate = f"{self.samplerate:.0f} Hz" if self.samplerate else "unknown"
        return f"samplerate={rate}, unitsize={self.unitsize}, probes={', '.join(self.probes)}"


def parse_sigrok_metadata(text: str) -> SigrokMetadata:
    """Parse the flat ``[section] key=value`` metadata of a SigRok capture."""
    values = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("[") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        values[key.strip().lower()] = value.strip()

    probes = []
    index = 1
    while f"probe{index}" in values:
        probes.append(values[f"probe{index}"])
        index += 1

    return SigrokMetadata(
        samplerate=parse_rate(values.get("samplerate", "")),
        unitsize=int(values.get("unitsize", "1") or "1"),
        probes=probes,
        capturefile=values.get("capturefile", "logic-1"),
        version=values.get("sigrok version", "unknown"),
        raw=values,
    )


@dataclass
class SigrokCapture:
    path: Path
    metadata: SigrokMetadata
    sample_bytes: bytes
    chunks: list

    @property
    def name(self) -> str:
        return self.path.name


def logic_chunk_key(name: str, prefix: str) -> tuple:
    """Sort ``logic-1-1``, ``logic-1-2`` ... numerically."""
    suffix = name[len(prefix) + 1:] if name.startswith(prefix + "-") else name
    try:
        return (0, int(suffix))
    except ValueError:
        return (1, suffix)


def read_sigrok_capture(path: Path) -> SigrokCapture:
    """Read a SigRok v2 ``.sr`` ZIP capture into one raw sample buffer."""
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        version = ""
        if "version" in names:
            version = archive.read("version").decode("ascii", "replace").strip()
        if version != "2":
            raise ValueError(f"{path}: unsupported SigRok capture version {version!r}")
        if "metadata" not in names:
            raise ValueError(f"{path}: no metadata member")
        meta = parse_sigrok_metadata(archive.read("metadata").decode("utf-8", "replace"))

        prefix = meta.capturefile
        chunks = [n for n in names if n == prefix or n.startswith(prefix + "-")]
        if not chunks:
            chunks = [n for n in names if n.startswith("logic-")]
        if not chunks:
            raise ValueError(f"{path}: no logic sample chunks")
        chunks.sort(key=lambda n: logic_chunk_key(n, prefix))
        sample_bytes = b"".join(archive.read(name) for name in chunks)

    if meta.unitsize != 1:
        size = meta.unitsize
        sample_bytes = bytes(
            int.from_bytes(sample_bytes[i:i + size], "little") & 0xFF
            for i in range(0, len(sample_bytes), size)
        )
    return SigrokCapture(path=path, metadata=meta, sample_bytes=sample_bytes, chunks=chunks)


# ---------------------------------------------------------------------------
# Bit-level helpers
# ---------------------------------------------------------------------------
def extract_bits(samples: bytes, bit: int) -> bytes:
    """Return one 0/1 byte per sample for probe ``bit``."""
    return bytes((value >> bit) & 1 for value in samples)


def count_transitions(bits: bytes) -> int:
    return sum(1 for i in range(1, len(bits)) if bits[i] != bits[i - 1])


def filter_glitches(bits: bytes, min_run: int = 2) -> bytes:
    """Fold pulses shorter than ``min_run`` samples into their neighbour.

    At 9600 baud on the 20 kHz captures a UART bit is ~2.08 samples, so a
    1-sample pulse cannot be a real bit.
    """
    if min_run <= 1 or not bits:
        return bits
    runs = []
    value = bits[0]
    length = 1
    for i in range(1, len(bits)):
        if bits[i] == value:
            length += 1
        else:
            runs.append([value, length, i - length])
            value = bits[i]
            length = 1
    runs.append([value, length, len(bits) - length])

    out = bytearray(bits)
    for index, (value, length, start) in enumerate(runs):
        if length >= min_run:
            continue
        replacement = 1 - value
        out[start:start + length] = bytes([replacement]) * length
    return bytes(out)


def run_lengths(bits: bytes, limit: int = 200000) -> list:
    """Return the run lengths of a bit stream (capped for very idle lines)."""
    if not bits:
        return []
    runs = []
    value = bits[0]
    length = 1
    for i in range(1, len(bits)):
        if bits[i] == value:
            length += 1
        else:
            runs.append(length)
            if len(runs) >= limit:
                return runs
            value = bits[i]
            length = 1
    runs.append(length)
    return runs
# ---------------------------------------------------------------------------
# UART decoding and frame assembly
# ---------------------------------------------------------------------------
@dataclass
class DecodedByte:
    start_sample: int
    value: int
    bits: tuple  # (start, b0..b7, stop) as sampled, LSB-first data
    stop_ok: bool


@dataclass
class Frame:
    start_sample: int
    time_s: float
    data: list
    stop_ok: bool
    bit_cells: tuple = ()

    def hex(self) -> str:
        return " ".join(f"{value:02X}" for value in self.data)


def checksum_ok(data: Sequence[int]) -> bool:
    return len(data) == FRAME_LEN and (sum(data[:CHECKSUM_SPAN]) & 0xFF) == data[CHECKSUM_INDEX]


def decode_uart(bits: bytes, samples_per_bit: float, invert: bool = False) -> tuple:
    """Decode 9600 8N1 UART from an oversampled single-probe bit stream.

    Returns ``(bytes, framing_errors)``.  Each byte is sampled at the centre
    of its start bit, eight data bits (LSB first) and stop bit; a low stop bit
    is counted as a framing error and the decoder resumes at the next edge.
    """
    if invert:
        bits = bytes(1 - value for value in bits)
    n = len(bits)
    out = []
    framing_errors = 0
    i = 1
    while i < n - 1:
        if bits[i - 1] == 1 and bits[i] == 0:
            edge = i - 0.5
            stop_index = int(round(edge + 9.5 * samples_per_bit))
            if stop_index >= n:
                break
            start_index = int(round(edge + 0.5 * samples_per_bit))
            if start_index < n and bits[start_index] != 0:
                i += 1
                continue
            sampled = []
            value = 0
            complete = True
            for k in range(8):
                index = int(round(edge + (1.5 + k) * samples_per_bit))
                if index >= n:
                    complete = False
                    break
                bit = bits[index]
                sampled.append(bit)
                value |= bit << k
            if not complete:
                break
            stop_ok = bits[stop_index] == 1
            if stop_ok:
                out.append(DecodedByte(
                    start_sample=int(round(edge)),
                    value=value,
                    bits=tuple([0] + sampled + [1]),
                    stop_ok=True,
                ))
                i = stop_index + 1
            else:
                framing_errors += 1
                i = int(edge + samples_per_bit) + 1
            continue
        i += 1
    return out, framing_errors


def assemble_frames(decoded: Sequence[DecodedByte], samplerate: float) -> tuple:
    """Group decoded bytes into checksum-valid 11-byte ``FE EF`` frames."""
    frames = []
    bad_candidates = []
    i = 0
    n = len(decoded)
    while i + 1 < n:
        if decoded[i].value == H1 and decoded[i + 1].value == H2:
            if i + FRAME_LEN <= n:
                candidate = [byte.value for byte in decoded[i:i + FRAME_LEN]]
                if checksum_ok(candidate):
                    frames.append(Frame(
                        start_sample=decoded[i].start_sample,
                        time_s=decoded[i].start_sample / samplerate,
                        data=candidate,
                        stop_ok=all(byte.stop_ok for byte in decoded[i:i + FRAME_LEN]),
                        bit_cells=tuple(byte.bits for byte in decoded[i:i + FRAME_LEN]),
                    ))
                    i += FRAME_LEN
                    continue
                bad_candidates.append(candidate)
            i += 1
        else:
            i += 1
    return frames, bad_candidates


def _score_decoding(bits: bytes, samples_per_bit: float) -> float:
    """Score a bit period by how many checksum-valid frames it produces."""
    decoded, framing_errors = decode_uart(bits, samples_per_bit)
    if not decoded:
        return -1.0
    frames, _ = assemble_frames(decoded, 1.0)
    headers = sum(
        1 for i in range(len(decoded) - 1)
        if decoded[i].value == H1 and decoded[i + 1].value == H2
    )
    return 1000.0 * len(frames) + 10.0 * headers + 0.01 * len(decoded) - framing_errors
def estimate_samples_per_bit(bits: bytes, baud: float, hint: Optional[float]) -> tuple:
    """Estimate samples/bit from run lengths, then refine by frame scoring.

    The shortest run is ~one UART bit (or an integer multiple if the capture
    never contains an isolated data pulse), so candidates are built from the
    shortest run and from the metadata-derived hint.
    """
    runs = run_lengths(bits)
    short = [length for length in runs if 2 <= length <= 64]
    if not short:
        return None, {"reason": "no UART-like pulses"}
    shortest = min(short)
    candidates = []
    if hint:
        candidates.append(("metadata", hint))
    for divisor in (1, 2, 3):
        candidates.append((f"shortest_run/{divisor}", shortest / divisor))

    window = min(len(bits), 80000)
    start = 0
    for index in range(1, len(bits)):
        if bits[index] != bits[index - 1]:
            start = max(0, index - 2000)
            break
    probe = bits[start:start + window]
    best = (None, -1.0, None)
    for label, centre in candidates:
        lo = max(1.2, centre * 0.75)
        hi = min(12.0, centre * 1.25)
        step = 0.02 if hi - lo > 0.4 else 0.01
        value = lo
        while value <= hi + 1e-9:
            score = _score_decoding(probe, value)
            if score > best[1]:
                best = (value, score, label)
            value += step
    if best[0] is None:
        return None, {"reason": "no candidate bit period produced bytes"}

    centre = best[0]
    value = max(1.1, centre - 0.06)
    hi = centre + 0.06
    while value <= hi + 1e-9:
        score = _score_decoding(probe, value)
        if score > best[1]:
            best = (value, score, best[2])
        value += 0.002

    # A correct metadata rate is more precise than the broad score plateau:
    # several nearby bit periods decode the same frames.  Prefer the metadata
    # hint whenever it scores essentially as well as the best candidate.
    if hint:
        hint_score = _score_decoding(probe, hint)
        if hint_score >= best[1] * 0.99:
            info = {"shortest_run": shortest, "window_samples": window,
                    "candidate": "metadata (validated)", "score": hint_score}
            return hint, info

    info = {"shortest_run": shortest, "window_samples": window,
            "candidate": best[2], "score": best[1]}
    return best[0], info


@dataclass
class ChannelDecode:
    probe: str
    bit: int
    samples_per_bit: float
    effective_samplerate: float
    baud: float
    inverted: bool
    transitions: int
    decoded_bytes: list
    frames: list
    bad_frames: list
    framing_errors: int
    direction: str = ""
    warnings: list = field(default_factory=list)

    @property
    def frame_count(self) -> int:
        return len(self.frames)

    @property
    def unframed_bytes(self) -> int:
        """Decoded bytes that are not part of a checksum-valid frame."""
        return max(0, len(self.decoded_bytes) - FRAME_LEN * len(self.frames))


def decode_channel(
    capture: SigrokCapture,
    probe: str,
    bit: int,
    args: argparse.Namespace,
) -> ChannelDecode:
    """Decode one probe of a capture into UART bytes and frames."""
    raw_bits = extract_bits(capture.sample_bytes, bit)
    transitions = count_transitions(raw_bits)
    bits = filter_glitches(raw_bits, 2)
    metadata_rate = capture.metadata.samplerate

    warnings = []
    info = {}
    if args.samples_per_bit and args.samples_per_bit > 0:
        samples_per_bit = float(args.samples_per_bit)
        info = {"candidate": "command line"}
    else:
        hint = (metadata_rate / args.baud) if metadata_rate else None
        samples_per_bit, info = estimate_samples_per_bit(bits, args.baud, hint)
        if samples_per_bit is None:
            samples_per_bit = hint or 2.0833
            warnings.append(
                f"could not auto-detect bit period ({info.get('reason')}); "
                f"using {samples_per_bit:.3f} samples/bit"
            )

    decoded, framing_errors = decode_uart(bits, samples_per_bit)
    inverted = False
    if not decoded:
        decoded, framing_errors = decode_uart(bits, samples_per_bit, invert=True)
        if decoded:
            inverted = True
            warnings.append("line polarity inverted for decoding")

    if args.samplerate and args.samplerate > 0:
        effective_rate = float(args.samplerate)
    else:
        effective_rate = samples_per_bit * args.baud
    frames, bad_frames = assemble_frames(decoded, effective_rate)

    if metadata_rate and not args.samplerate:
        mismatch = abs(effective_rate - metadata_rate) / metadata_rate
        if mismatch > 0.05:
            warnings.append(
                f"metadata samplerate {metadata_rate:.0f} Hz does not match the "
                f"waveform: {samples_per_bit:.3f} samples/bit at {args.baud} baud "
                f"implies {effective_rate:.0f} Hz ({info.get('candidate')}); "
                f"timestamps use the implied rate"
            )

    return ChannelDecode(
        probe=probe,
        bit=bit,
        samples_per_bit=samples_per_bit,
        effective_samplerate=effective_rate,
        baud=args.baud,
        inverted=inverted,
        transitions=transitions,
        decoded_bytes=decoded,
        frames=frames,
        bad_frames=bad_frames,
        framing_errors=framing_errors,
        warnings=warnings,
    )
# ---------------------------------------------------------------------------
# Temperature decoding (mirrors components/cubean_metric_handler)
# ---------------------------------------------------------------------------
def _clamp(value: float, low: float, high: float) -> float:
    return low if value < low else (high if value > high else value)


def _log_ratio(raw: int) -> float:
    raw = int(_clamp(int(raw), 1, ADC_MAX - 1))
    return math.log(raw / (ADC_MAX - raw))


def temp_low_c(raw: int) -> float:
    x = _log_ratio(raw)
    return LOW_A + LOW_B * x + LOW_C * (x * x * x)


def temp_high_c(raw: int) -> float:
    arg = _clamp(HIGH_SLOPE * float(raw) - HIGH_OFFSET, -1.0, 1.0)
    return -HIGH_GAIN * math.asin(arg) + HIGH_INTERCEPT


def temp_high_poly3_c(raw: int) -> float:
    x = _log_ratio(raw)
    return HIGH_POLY_A + HIGH_POLY_B * x + HIGH_POLY_C * (x * x * x)


def family_name(nibble: int) -> Optional[str]:
    return FAMILY_NAMES.get(nibble)


def state_name(code: int) -> str:
    return STATE_NAMES.get(code, f"unlisted/unknown (0x{code:X})")


def mode_name(value: int) -> str:
    return MODE_NAMES.get(value, f"unlisted/unknown (0x{value:02X})")


# ---------------------------------------------------------------------------
# Frame field decoding
# ---------------------------------------------------------------------------
@dataclass
class ControlFrame:
    frame: Frame
    filter_level: int
    heat: int
    fan: int
    mode: int
    family_nibble: int
    family: Optional[str]
    state_code: int
    state: str

    def key(self) -> tuple:
        return (self.filter_level, self.heat, self.fan, self.mode,
                self.family_nibble, self.state_code)


@dataclass
class StatusFrame:
    frame: Frame
    raw: int
    res: tuple
    low_c: float
    high_c: float
    poly3_c: float
    family: str
    family_source: str
    temp_c: float
    panel_family: Optional[str] = None
    continuity_guard: bool = False


def decode_control_frames(channel: ChannelDecode) -> list:
    frames = []
    for frame in channel.frames:
        data = frame.data
        state_byte = data[STATE_BYTE]
        family_nibble = state_byte & 0xF0
        state_code = state_byte & 0x0F
        frames.append(ControlFrame(
            frame=frame,
            filter_level=data[FILTER_BYTE],
            heat=data[HEAT_BYTE],
            fan=data[FAN_BYTE],
            mode=data[MODE_BYTE],
            family_nibble=family_nibble,
            family=family_name(family_nibble),
            state_code=state_code,
            state=state_name(state_code),
        ))
    return frames


def decode_status_frames(
    channel: ChannelDecode,
    control_frames: Sequence[ControlFrame],
    family_ttl: float,
) -> list:
    """Decode status frames, choosing the temperature family per frame.

    The panel's ``[7]`` high nibble is authoritative while fresh (2 s TTL in
    the firmware), otherwise the firmware's automatic selection is mirrored:
    raw >= 3820 can only be LOW, raw <= 1800 can only be HIGH, and ambiguous
    codes pick the curve closest to the previous decoded value.
    """
    import bisect

    control_times = [control.frame.time_s for control in control_frames]
    out = []
    previous_temp = None
    for frame in channel.frames:
        data = frame.data
        raw = (data[TEMP_MSB_BYTE] << 8) | data[TEMP_LSB_BYTE]
        low = temp_low_c(raw)
        high = temp_high_c(raw)
        poly3 = temp_high_poly3_c(raw)

        family = None
        source = "auto"
        index = bisect.bisect_right(control_times, frame.time_s + 0.05) - 1
        if index >= 0:
            control = control_frames[index]
            if frame.time_s - control.frame.time_s <= family_ttl:
                family = control.family
                source = "panel"

        panel_family = family
        guard_applied = False
        if family == "LOW":
            temp = low
        elif family == "HIGH":
            temp = high
        elif family is None and source == "panel":
            # Unrecognised panel nibble: the reference compares LOW poly3 and
            # HIGH poly3 against 80 C and uses the closer one.
            if abs(low - 80.0) < abs(poly3 - 80.0):
                family, temp = "LOW", low
            else:
                family, temp = "HIGH", poly3
        else:
            source = "auto"
            if raw >= LOW_ONLY_MIN_RAW:
                family = "LOW"
            elif raw <= HIGH_ONLY_MAX_RAW:
                family = "HIGH"
            elif previous_temp is None:
                family = "LOW"
            else:
                family = "LOW" if abs(low - previous_temp) <= abs(high - previous_temp) else "HIGH"
            temp = low if family == "LOW" else high

        # The panel's family nibble changes ~0.4 s before the roaster switches
        # its ADC range, so a naive panel-family decode briefly reports a ~100 C
        # spike. Mirror the firmware's 50 C plausibility guard: if the selected
        # curve jumps implausibly far and the other curve is closer to the last
        # value, follow the other curve for this frame.
        if previous_temp is not None and abs(temp - previous_temp) >= 50.0:
            other_family = "HIGH" if family == "LOW" else "LOW"
            other_temp = high if other_family == "HIGH" else low
            if abs(other_temp - previous_temp) < abs(temp - previous_temp):
                family = other_family
                temp = other_temp
                guard_applied = True
                source = source + " + continuity guard"

        out.append(StatusFrame(
            frame=frame,
            raw=raw,
            res=tuple(data[4:8]),
            low_c=low,
            high_c=high,
            poly3_c=poly3,
            family=family,
            family_source=source,
            temp_c=temp,
            panel_family=panel_family,
            continuity_guard=guard_applied,
        ))
        previous_temp = temp
    return out
# ---------------------------------------------------------------------------
# Capture analysis
# ---------------------------------------------------------------------------
def direction_scores(channel: ChannelDecode) -> tuple:
    """Score how well a channel's frames fit the control/status layouts."""
    total = len(channel.frames)
    if not total:
        return (0.0, 0.0)
    control = 0
    status = 0
    for frame in channel.frames:
        data = frame.data
        if (data[3] == 0 and 1 <= data[2] <= 5
                and data[8] == MARKER_A and data[9] == MARKER_B
                and data[6] in MODE_NAMES):
            control += 1
        raw = (data[TEMP_MSB_BYTE] << 8) | data[TEMP_LSB_BYTE]
        if (1 <= raw <= ADC_MAX - 1 and data[4] == 0 and data[5] == 0
                and data[7] == 0
                and data[8] == MARKER_A and data[9] == MARKER_B):
            status += 1
    return (control / total, status / total)


def assign_directions(channels: Sequence[ChannelDecode], overrides: dict) -> None:
    """Set ``channel.direction`` to ``control``, ``status`` or ``unused``."""
    for channel in channels:
        if not channel.frames and channel.probe not in overrides:
            channel.direction = "unused"
    if overrides:
        for channel in channels:
            if channel.probe in overrides:
                channel.direction = overrides[channel.probe]
        remaining = [c for c in channels if not c.direction]
        used = {c.direction for c in channels if c.direction}
        for channel in remaining:
            channel.direction = "status" if "control" in used else "control"
            used.add(channel.direction)
        return

    scored = sorted(
        ((c, *direction_scores(c)) for c in channels if c.direction != "unused"),
        key=lambda item: max(item[1], item[2]),
        reverse=True,
    )
    control_assigned = status_assigned = False
    for channel, control_score, status_score in scored:
        if control_score <= 0 and status_score <= 0:
            continue
        if control_score >= status_score and not control_assigned:
            channel.direction = "control"
            control_assigned = True
        elif status_score > control_score and not status_assigned:
            channel.direction = "status"
            status_assigned = True
    for channel in channels:
        if not channel.direction:
            channel.direction = "status" if not status_assigned else "control"
            if channel.direction == "status":
                status_assigned = True
            else:
                control_assigned = True


def median_interval(frames: Sequence[Frame]) -> Optional[float]:
    """Median spacing between frames, in samples, ignoring long gaps."""
    if len(frames) < 2:
        return None
    gaps = [frames[i + 1].start_sample - frames[i].start_sample
            for i in range(len(frames) - 1)]
    median = statistics.median(gaps)
    trimmed = [gap for gap in gaps if gap <= median * 3]
    return statistics.median(trimmed) if trimmed else median


def transaction_lags(control_frames: Sequence[ControlFrame],
                     status_frames: Sequence[StatusFrame]) -> list:
    """Time from each control frame to the next status frame (request/response)."""
    import bisect
    status_times = [status.frame.time_s for status in status_frames]
    lags = []
    for control in control_frames:
        index = bisect.bisect_left(status_times, control.frame.time_s)
        if index < len(status_times):
            lag = status_times[index] - control.frame.time_s
            if -0.01 <= lag <= 0.05:
                lags.append(lag)
    return lags


def pearson(xs: Sequence[float], ys: Sequence[float]) -> Optional[float]:
    if len(xs) < 3 or len(xs) != len(ys):
        return None
    mean_x = sum(xs) / len(xs)
    mean_y = sum(ys) / len(ys)
    cov = sum((x - mean_x) * (y - mean_y) for x, y in zip(xs, ys))
    var_x = sum((x - mean_x) ** 2 for x in xs)
    var_y = sum((y - mean_y) ** 2 for y in ys)
    if var_x <= 0 or var_y <= 0:
        return None
    return cov / math.sqrt(var_x * var_y)


@dataclass
class CaptureAnalysis:
    capture: SigrokCapture
    channels: list
    control_channel: Optional[ChannelDecode]
    status_channel: Optional[ChannelDecode]
    control_frames: list
    status_frames: list
    family_ttl: float
    warnings: list = field(default_factory=list)
    extra: dict = field(default_factory=dict)

    @property
    def name(self) -> str:
        return self.capture.name

    @property
    def duration_s(self) -> float:
        channel = self.status_channel or self.control_channel
        if channel is None:
            return 0.0
        return len(self.capture.sample_bytes) / channel.effective_samplerate

    @property
    def samplerate(self) -> Optional[float]:
        channel = self.status_channel or self.control_channel
        return channel.effective_samplerate if channel else self.capture.metadata.samplerate


def probe_bit(probe: str) -> Optional[int]:
    match = re.match(r"^D(\d+)$", probe.strip().upper())
    return int(match.group(1)) if match else None


def parse_direction_map(text: Optional[str]) -> dict:
    if not text:
        return {}
    mapping = {}
    for part in text.split(","):
        if "=" not in part:
            raise SystemExit(f"--map expects PROBE=control|status, got {part!r}")
        probe, _, direction = part.partition("=")
        direction = direction.strip().lower()
        if direction not in ("control", "status"):
            raise SystemExit(f"--map direction must be control or status, got {direction!r}")
        mapping[probe.strip().upper()] = direction
    return mapping
def control_transitions(control_frames: Sequence[ControlFrame]) -> list:
    out = []
    previous = None
    for control in control_frames:
        key = control.key()
        if key != previous:
            out.append(control)
            previous = key
    return out


def bit_fractions(values: Sequence[int]) -> list:
    if not values:
        return [0.0] * 8
    return [sum((value >> bit) & 1 for value in values) / len(values) for bit in range(8)]


def find_drop_event(analysis: CaptureAnalysis) -> Optional[dict]:
    """Locate the state -> BeanCoolingHighTemp (0xE) transition, if present."""
    previous = None
    for index, control in enumerate(analysis.control_frames):
        if control.state_code == 0xE and previous is not None and previous != 0xE:
            event_time = control.frame.time_s
            control_window = [c for c in analysis.control_frames
                              if abs(c.frame.time_s - event_time) <= 2.0]
            status_window = [s for s in analysis.status_frames
                             if abs(s.frame.time_s - event_time) <= 2.0]
            control_values = {
                byte: sorted({c.frame.data[byte] for c in control_window})
                for byte in range(2, 10)
            }
            status_values = {
                byte: sorted({s.frame.data[byte] for s in status_window})
                for byte in range(2, 10)
            }
            return {
                "time_s": event_time,
                "control_index": index,
                "previous_state": previous,
                "control_values": control_values,
                "status_values": status_values,
                "status_raws": sorted({
                    (s.frame.data[TEMP_MSB_BYTE] << 8) | s.frame.data[TEMP_LSB_BYTE]
                    for s in status_window
                }),
                "status_frames": len(status_window),
            }
        previous = control.state_code
    return None


def compute_extra(analysis: CaptureAnalysis) -> dict:
    extra = {}
    control = analysis.control_frames
    status = analysis.status_frames

    if control:
        interval = median_interval([c.frame for c in control])
        extra["control_interval_s"] = (
            interval / analysis.control_channel.effective_samplerate if interval else None
        )
    if status:
        interval = median_interval([s.frame for s in status])
        extra["status_interval_s"] = (
            interval / analysis.status_channel.effective_samplerate if interval else None
        )
    lags = transaction_lags(control, status)
    extra["lag_median_s"] = statistics.median(lags) if lags else None
    extra["control_transitions"] = control_transitions(control)

    extra["state_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.state_code != control[i - 1].state_code
    ]
    extra["mode_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.mode != control[i - 1].mode
    ]
    extra["family_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.family_nibble != control[i - 1].family_nibble
    ]
    extra["heat_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.heat != control[i - 1].heat
    ]
    extra["fan_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.fan != control[i - 1].fan
    ]
    extra["filter_changes"] = [
        c for i, c in enumerate(control)
        if i == 0 or c.filter_level != control[i - 1].filter_level
    ]

    if status:
        temps = [s.temp_c for s in status]
        extra["temp"] = {
            "first": temps[0],
            "last": temps[-1],
            "min": min(temps),
            "max": max(temps),
            "first_raw": status[0].raw,
            "last_raw": status[-1].raw,
        }
        extra["reserved_bytes"] = {
            byte: sorted({s.frame.data[byte] for s in status})
            for byte in (4, 5, 6, 7)
        }
        status6 = [s.frame.data[6] for s in status]
        extra["status6"] = {
            "values": status6,
            "min": min(status6),
            "max": max(status6),
            "mean": sum(status6) / len(status6),
            "changes": sum(1 for i in range(1, len(status6)) if status6[i] != status6[i - 1]),
            "bit_fractions": bit_fractions(status6),
            "corr_temp": pearson(status6, temps),
        }
        switches = []
        panel_changes = [
            c for i, c in enumerate(control)
            if i > 0 and c.family_nibble != control[i - 1].family_nibble
        ]
        for index in range(1, len(status)):
            current = status[index]
            previous = status[index - 1]
            if current.family != previous.family or abs(current.raw - previous.raw) > 1000:
                nibble = None
                lead = None
                for control_frame in reversed(control):
                    if control_frame.frame.time_s <= current.frame.time_s + 0.05:
                        nibble = control_frame.family_nibble
                        break
                for change in reversed(panel_changes):
                    if change.frame.time_s <= current.frame.time_s:
                        lead = current.frame.time_s - change.frame.time_s
                        break
                switches.append({
                    "time_s": current.frame.time_s,
                    "raw_before": previous.raw,
                    "raw_after": current.raw,
                    "temp_before": previous.temp_c,
                    "temp_after": current.temp_c,
                    "family_before": previous.family,
                    "family_after": current.family,
                    "panel_nibble": nibble,
                    "panel_lead_s": lead,
                })
        extra["temp_switches"] = switches
        extra["continuity_guarded_frames"] = sum(
            1 for status_frame in status if status_frame.continuity_guard
        )

        # Temperature change observed while the panel reports each state.
        import bisect
        control_times = [c.frame.time_s for c in control]
        groups = {}
        for status_frame in status:
            index = bisect.bisect_right(control_times, status_frame.frame.time_s + 0.05) - 1
            if index >= 0:
                groups.setdefault(control[index].state_code, []).append(status_frame.temp_c)
        extra["temp_by_state"] = {
            code: {
                "count": len(values),
                "first": values[0],
                "last": values[-1],
                "min": min(values),
                "max": max(values),
            }
            for code, values in groups.items()
        }
        extra["drop_event"] = find_drop_event(analysis) if control else None
    return extra
def analyze_capture(path: Path, args: argparse.Namespace) -> CaptureAnalysis:
    capture = read_sigrok_capture(path)
    probes = capture.metadata.probes or ["D0", "D1"]
    channels = []
    for probe in probes:
        bit = probe_bit(probe)
        if bit is None or bit >= capture.metadata.unitsize * 8:
            continue
        if args.probes and probe.upper() not in args.probes:
            continue
        channels.append(decode_channel(capture, probe.upper(), bit, args))

    assign_directions(channels, parse_direction_map(args.map))
    idle_probes = [c.probe for c in channels if c.direction == "unused"]
    active_channels = [c for c in channels if c.direction != "unused"]
    channels = active_channels
    control_channel = next((c for c in channels if c.direction == "control"), None)
    status_channel = next((c for c in channels if c.direction == "status"), None)

    control_frames = decode_control_frames(control_channel) if control_channel else []
    status_frames = (
        decode_status_frames(status_channel, control_frames, args.family_ttl)
        if status_channel else []
    )

    warnings = []
    for channel in channels:
        warnings.extend(f"{channel.probe}: {warning}" for warning in channel.warnings)

    analysis = CaptureAnalysis(
        capture=capture,
        channels=channels,
        control_channel=control_channel,
        status_channel=status_channel,
        control_frames=control_frames,
        status_frames=status_frames,
        family_ttl=args.family_ttl,
        warnings=warnings,
    )
    analysis.extra = compute_extra(analysis)
    analysis.extra["idle_probes"] = idle_probes
    return analysis
# ---------------------------------------------------------------------------
# Markdown report rendering
# ---------------------------------------------------------------------------
def md_hex(data: Sequence[int]) -> str:
    return " ".join(f"{value:02X}" for value in data)


def fmt_rate(rate: Optional[float]) -> str:
    if not rate:
        return "unknown"
    if rate >= 1e6:
        return f"{rate / 1e6:g} MHz"
    if rate >= 1e3:
        return f"{rate / 1e3:g} kHz"
    return f"{rate:g} Hz"


def control_row(control: ControlFrame) -> str:
    data = control.frame.data
    return (
        f"| {control.frame.time_s:7.3f} | `{md_hex(data)}` | {control.filter_level} "
        f"| {control.heat} | {control.fan} | 0x{control.mode:02X} ({mode_name(control.mode)}) "
        f"| 0x{control.family_nibble:02X} ({control.family or 'unknown'}) "
        f"| 0x{control.state_code:X} ({control.state}) |"
    )


def render_dataset(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Data set",
        "",
        "| capture | duration | metadata rate | effective rate | channels | control/status frames |",
        "|---|---:|---:|---:|---|---:|",
    ]
    for analysis in analyses:
        channels = ", ".join(f"{c.probe}→{c.direction or '?'}" for c in analysis.channels)
        idle = analysis.extra.get("idle_probes") or []
        if idle:
            channels += f" (idle: {', '.join(idle)})"
        lines.append(
            f"| `{analysis.name}` | {analysis.duration_s:.2f} s "
            f"| {fmt_rate(analysis.capture.metadata.samplerate)} "
            f"| {fmt_rate(analysis.samplerate)} | {channels} "
            f"| {len(analysis.control_frames)}/{len(analysis.status_frames)} |"
        )
    lines.append("")
    return lines


def render_method() -> list:
    return [
        "## Decoding method",
        "",
        "1. `.sr` is a SigRok v2 ZIP: `version` = `2`, `metadata` (samplerate, "
        "unitsize, probes) and raw `logic-1-N` sample blobs (1 byte/sample here, "
        "one bit per probe).",
        "2. Each probe is reduced to a bit stream, 1-sample glitches are folded "
        "into their neighbour, and the samples-per-bit is estimated from the "
        "run-length histogram and refined by scoring checksum-valid frames. The "
        "implied sample rate (`samples_per_bit × 9600`) is used for the time "
        "axis and compared with the metadata rate.",
        "3. The UART is decoded as 8N1: start bit, 8 data bits LSB-first, stop "
        "bit. The raw samples of those ten bit cells are kept for the bit-level "
        "appendix.",
        "4. Bytes are grouped into the 11-byte `FE EF … AA 55 CHK` transactions; "
        "`CHK = sum(frame[0..9]) & 0xFF` is validated. On a checksum failure the "
        "scanner advances one byte and resynchronises on the next `FE EF`.",
        "5. The two probes are classified as `control` (panel/controller → HW "
        "control: `[3]=0`, `[2]` filter 1–5, `[6]` mode, `[7]` family|state) and "
        "`status` (roaster → controller: `[2]/[3]` raw temperature, `[4]/[5]/[7]` "
        "zero). `--map` overrides the automatic choice.",
        "6. Control frames use the documented field names; status frames use the "
        "LOW/HIGH/poly3 curves from "
        "`components/cubean_metric_handler/src/cubean_metric_handler.cpp`. The "
        "temperature family comes from the freshest panel frame (2 s TTL) or, "
        "when no panel frame is fresh, the firmware's automatic range/continuity "
        "selection.",
        "",
    ]


def render_global_summary(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Cross-capture summary",
        "",
        "| capture | control state sequence | `[6]` values | family nibbles | temp first → last | family switches | status `[6]` |",
        "|---|---|---|---|---|---|---|",
    ]
    for analysis in analyses:
        extra = analysis.extra
        states = []
        for control in analysis.control_frames:
            if not states or states[-1] != control.state_code:
                states.append(control.state_code)
        state_text = " → ".join(f"0x{code:X} {state_name(code)}" for code in states)
        modes = sorted({c.mode for c in analysis.control_frames})
        mode_text = ", ".join(f"0x{value:02X}" for value in modes) or "—"
        nibbles = sorted({c.family_nibble for c in analysis.control_frames})
        nibble_text = ", ".join(f"0x{value:02X}" for value in nibbles) or "—"
        temp = extra.get("temp")
        temp_text = (
            f"{temp['first']:.1f} → {temp['last']:.1f} °C "
            f"(min {temp['min']:.1f}, max {temp['max']:.1f})"
            if temp else "—"
        )
        switches = len(extra.get("temp_switches", []))
        status6 = extra.get("status6")
        status6_text = (
            f"0x{status6['min']:02X}–0x{status6['max']:02X} (mean {status6['mean']:.1f})"
            if status6 else "—"
        )
        lines.append(
            f"| `{analysis.name}` | {state_text or '—'} | {mode_text} | {nibble_text} "
            f"| {temp_text} | {switches} | {status6_text} |"
        )
    lines.append("")
    return lines
def render_temperature_section(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Temperature format (question 1)",
        "",
        "The temperature is **not** a linear field. The roaster sends a 12-bit "
        "ADC code, big-endian, in status bytes `[2]` (MSB) and `[3]` (LSB). The "
        "code is decoded with two overlapping calibration curves, selected by "
        "the panel's `[7]` high nibble:",
        "",
        "```text",
        "x = ln(raw / (4095 - raw))",
        "LOW  family (below ~80 °C): y = 74.49 - 24.65·x - 0.24·x³",
        "HIGH family (above ~80 °C): y = -66.198·asin(clamp(0.00063224·raw - 1.4507, -1, 1)) + 162.93",
        "HIGH poly3 fallback:        y = 171.917 - 38.975·x + 0.536·x³",
        "```",
        "",
        "The two ranges meet at ~80 °C but at **different raw codes**: about "
        "1820–1830 on LOW and about 3797–3809 on HIGH. The captures contain "
        "exactly this hand-off, which is why a single raw code cannot be "
        "converted without the family:",
        "",
        "| capture | time | raw before → after | decoded before → after | family | panel nibble (lead) |",
        "|---|---:|---|---|---|---|",
    ]
    for analysis in analyses:
        for switch in analysis.extra.get("temp_switches", []):
            nibble = switch["panel_nibble"]
            lead = switch.get("panel_lead_s")
            nibble_text = f"0x{nibble:02X}" if nibble is not None else "—"
            if lead is not None:
                nibble_text += f" ({lead:.2f} s early)"
            lines.append(
                f"| `{analysis.name}` | {switch['time_s']:.2f} s "
                f"| {switch['raw_before']} → {switch['raw_after']} "
                f"| {switch['temp_before']:.1f} → {switch['temp_after']:.1f} °C "
                f"| {switch['family_before']} → {switch['family_after']} "
                f"| {nibble_text} |"
            )
    lines.extend([
        "",
        "Important detail: the panel's family nibble changes about **0.4 s before** "
        "the roaster actually switches its ADC range (and the roaster briefly emits "
        "an intermediate raw code such as 2101 during the transition). A decoder "
        "that blindly follows the freshest panel nibble therefore reports a ~100 °C "
        "spike for a few frames. This analysis applies the firmware's 50 °C "
        "plausibility/continuity guard, which keeps the reported value on the other "
        "curve until the raw code has really switched. Per-capture results:",
        "",
        "| capture | first raw → last raw | decoded first → last | curve families used | guarded frames | filename check |",
        "|---|---|---|---|---:|---|",
    ])
    for analysis in analyses:
        extra = analysis.extra
        temp = extra.get("temp")
        if not temp:
            continue
        families = sorted({s.family for s in analysis.status_frames})
        lines.append(
            f"| `{analysis.name}` | {temp['first_raw']} → {temp['last_raw']} "
            f"| {temp['first']:.1f} → {temp['last']:.1f} °C "
            f"| {', '.join(families)} "
            f"| {extra.get('continuity_guarded_frames', 0)} | {intent_verdict(analysis)} |"
        )
    lines.extend([
        "",
        "The panel's `[7]` high nibble is more than a family: the observed values "
        "`0x00/0x20/0x30/0x60/0x70` decompose into bit 4 (`0x10`, HIGH range), "
        "bit 5 (`0x20`, powered/running) and bit 6 (`0x40`, cooling context). "
        "This is why `classify_temperature_family()` accepts `0x00/0x20/0x60` as "
        "LOW and `0x30/0x70` as HIGH: bit 4 is the actual range bit.",
        "",
    ])
    return lines
def _value_sets(frames: Sequence[ControlFrame], attribute: str) -> str:
    values = sorted({getattr(frame, attribute) for frame in frames})
    return ", ".join(str(value) for value in values)


def state_observations(analyses: Sequence[CaptureAnalysis]) -> list:
    rows = []
    for analysis in analyses:
        groups = {}
        for control in analysis.control_frames:
            groups.setdefault(control.state_code, []).append(control)
        temps = analysis.extra.get("temp_by_state", {})
        for code, frames in groups.items():
            temp = temps.get(code)
            rows.append({
                "capture": analysis.name,
                "code": code,
                "name": state_name(code),
                "count": len(frames),
                "t_first": frames[0].frame.time_s,
                "t_last": frames[-1].frame.time_s,
                "heat": _value_sets(frames, "heat"),
                "fan": _value_sets(frames, "fan"),
                "mode": ", ".join(f"0x{v:02X}" for v in sorted({f.mode for f in frames})),
                "temp_first": temp["first"] if temp else None,
                "temp_last": temp["last"] if temp else None,
            })
    return rows


def render_state_section(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## State byte `[7]` low nibble (question 2)",
        "",
        "The low nibble of `[7]` is the roaster state. The captures contain the "
        "documented cooling/active codes plus one undocumented code (`0x1`):",
        "",
        "| capture | state | document name | frames | time span | heat | fan | mode | temperature |",
        "|---|---|---|---:|---|---|---|---|---|",
    ]
    for row in state_observations(analyses):
        temp = (
            f"{row['temp_first']:.1f} → {row['temp_last']:.1f} °C"
            if row["temp_first"] is not None else "—"
        )
        lines.append(
            f"| `{row['capture']}` | 0x{row['code']:X} | {row['name']} "
            f"| {row['count']} | {row['t_first']:.2f}–{row['t_last']:.2f} s "
            f"| {row['heat']} | {row['fan']} | {row['mode']} | {temp} |"
        )
    lines.extend([
        "",
        "What the captures show:",
        "",
        "* **`0x0` idle gates the heater.** In `initial_heat` the panel sends "
        "heat `100` and fan `20` for 14.8 s while `state = 0x0`; the raw "
        "temperature is flat. At 14.8 s the same setpoints are sent with "
        "`state = 0x5` and the raw code starts falling immediately (temperature "
        "rises). Idle means \"drum/heaters not running\", not \"setpoints zero\".",
        "* **`0x5` active** is the heat-up state. `heat_to_100c` runs in `0x5` "
        "from 63 °C to ~102 °C, including the LOW→HIGH range hand-off at 80 °C.",
        "* **`0x6`** appears at two roast/cool transitions. In "
        "`preheat_to_roast` it appears at the same instant heat goes 0 → 100; in "
        "`roast_to_cool` it is the initial state (heat 20, fan 85, ~182 °C) "
        "before `0xE`. The documentation label `ActiveCoolingAuto` fits the "
        "second context, but not obviously the first.",
        "* **`0x8` bean-cooling-low-temp** is the `off-cooling` capture: heat "
        "0, fan 100, 81.6 → 74.0 °C.",
        "* **`0xE` bean-cooling-high-temp** is the only state change in "
        "`roast_to_cool` (3.06 s, ~182 °C) and is the closest thing to a drop "
        "signal in the captures (see the door section).",
        "* **`0x1` is undocumented.** `preheat_to_roast` starts in `0x1` at "
        "~161 °C with heat 0 and fan 20; 3.9 s later the panel switches to "
        "`0x6` and applies heat 100. It looks like a preheat/hold state, but the "
        "captures cannot prove it.",
        "",
    ])
    return lines
def mode_observations(analyses: Sequence[CaptureAnalysis]) -> list:
    rows = []
    for analysis in analyses:
        groups = {}
        for control in analysis.control_frames:
            groups.setdefault(control.mode, []).append(control)
        for mode, frames in groups.items():
            rows.append({
                "capture": analysis.name,
                "mode": mode,
                "name": mode_name(mode),
                "count": len(frames),
                "heat": _value_sets(frames, "heat"),
                "fan": _value_sets(frames, "fan"),
                "states": ", ".join(f"0x{c:X}" for c in sorted({f.state_code for f in frames})),
            })
    return rows


def render_mode_section(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Drum / mode byte `[6]` (question 2)",
        "",
        "`docs/cubean_wire_protocol.md` describes `[6]` as `0x02` while `fan > 0`, "
        "else the drum value, and `README.md` summarises it as `0x02` running / "
        "`0x00` stopped. The captures show three distinct values with a different "
        "pattern:",
        "",
        "| capture | `[6]` | interpretation | frames | heat | fan | states |",
        "|---|---|---|---:|---|---|---|",
    ]
    for row in mode_observations(analyses):
        lines.append(
            f"| `{row['capture']}` | 0x{row['mode']:02X} | {row['name']} "
            f"| {row['count']} | {row['heat']} | {row['fan']} | {row['states']} |"
        )
    lines.extend([
        "",
        "Findings:",
        "",
        "* `0x00` is the stopped/idle mode. It occurs during boot and for the "
        "first 14.8 s of `initial_heat` even though `fan = 20` and `heat = 100` "
        "are already in the frame. So the rule \"`0x02` while fan > 0\" does not "
        "hold: the mode byte, not the fan field, enables the machine.",
        "* `0x02` is the roast/heating mode (`initial_heat` after 14.8 s, "
        "`heat_to_100c`, `preheat_to_roast`, `roast_to_cool`).",
        "* `0x01` is the cooling mode (`off-cooling`: heat 0, fan 100). `0x01` "
        "is not produced by the reference `sendRoasterMessage()` path that writes "
        "`0x02` whenever `fan > 0`.",
        "* No value above `0x02` appears in any capture. A bit-field reading is "
        "possible (bit 0 = drum/cooler, bit 1 = roast; consistent with the "
        "HiBean/CuLink `DRUM;<0|1>` and `COOL;<0-100>` commands), but a small "
        "enum (0 = stopped, 1 = cooling, 2 = roast) fits the data equally well. "
        "A capture that runs the drum without heat and without cooling would "
        "distinguish the two.",
        "",
    ])
    return lines


def render_door_section(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Door open / drop (question 3)",
        "",
        "The captures contain no dedicated door-open byte or bit. The clearest "
        "candidate event is the drop-like transition in "
        "`roast_to_cool_and_out_of_roast`: `state` changes from `0x6` to `0xE` "
        "at 3.06 s (still ~182 °C), and the heater setpoint drops 20 → 0 at "
        "6.26 s. For a ±2 s window around the state change:",
        "",
    ]
    for analysis in analyses:
        event = analysis.extra.get("drop_event")
        if not event:
            continue
        changed_control = [
            f"`[{byte}]` {', '.join(f'0x{v:02X}' for v in values)}"
            for byte, values in event["control_values"].items() if len(values) > 1
        ]
        unchanged_control = [
            f"`[{byte}]`=0x{values[0]:02X}"
            for byte, values in event["control_values"].items() if len(values) == 1
        ]
        changed_status = [
            f"`[{byte}]` {', '.join(f'0x{v:02X}' for v in values)}"
            for byte, values in event["status_values"].items()
            if 4 <= byte <= 7 and len(values) > 1
        ]
        fixed_status = [
            f"`[{byte}]`=0x{values[0]:02X}"
            for byte, values in event["status_values"].items()
            if 4 <= byte <= 7 and len(values) == 1
        ]
        raws = event.get("status_raws") or []
        raw_text = f"{raws[0]}–{raws[-1]} ({len(raws)} distinct)" if raws else "—"
        lines.extend([
            f"**`{analysis.name}`** — state `0x{event['previous_state']:X}` → `0xE` "
            f"at {event['time_s']:.2f} s ({event['status_frames']} status frames in the window)",
            "",
            f"* control bytes that changed: {', '.join(changed_control) or 'none'}",
            f"* control bytes that stayed fixed: {', '.join(unchanged_control) or 'none'}",
            f"* status bytes `[4]`–`[7]` that changed: {', '.join(changed_status) or 'none'} "
            f"(fixed: {', '.join(fixed_status) or 'none'})",
            f"* status temperature raw (`[2]/[3]`): {raw_text}",
            "",
        ])
    lines.extend([
        "Interpretation: the only protocol-level change at the drop-like event is "
        "the state nibble (`0x6` → `0xE`, the documented "
        "`BeanCoolingHighTemp`). The roaster status frame changes nothing: "
        "`[4]`, `[5]` and `[7]` stay `0x00` and the undocumented `[6]` keeps its "
        "pre-drop value. If a door switch exists, it is either folded into "
        "state `0xE`/`0x6` or not exposed on this link.",
        "",
        "To prove whether a door sensor exists, the decisive capture is: with "
        "the drum idle and the machine cool, open and close the bean door "
        "several times. If any bit of `[6]`, `[7]` or a status byte toggles "
        "with the door and nothing else, that is the door signal. In the "
        "captures we have, opening the door during a roast is indistinguishable "
        "from entering state `0xE`.",
        "",
    ])
    return lines
def render_status_reserved_section(analyses: Sequence[CaptureAnalysis]) -> list:
    lines = [
        "## Roaster status reserved bytes (new finding)",
        "",
        "The documentation says status bytes `[4]`–`[7]` are unused/reserved and "
        "that `main.cpp` reads only `[2]/[3]`. In the captures `[4]`, `[5]` and "
        "`[7]` are indeed always `0x00`, but **`[6]` is not**: it is a "
        "slowly-varying 8-bit value once the machine runs.",
        "",
        "| capture | status `[4]` | status `[5]` | status `[7]` | status `[6]` min–max (mean) | `[6]` changes | corr(`[6]`, °C) |",
        "|---|---|---|---|---|---:|---:|",
    ]
    for analysis in analyses:
        extra = analysis.extra
        reserved = extra.get("reserved_bytes")
        status6 = extra.get("status6")
        if not reserved or not status6:
            continue
        corr = status6["corr_temp"]
        corr_text = f"{corr:+.2f}" if corr is not None else "—"
        lines.append(
            f"| `{analysis.name}` | {', '.join(f'0x{v:02X}' for v in reserved[4])} "
            f"| {', '.join(f'0x{v:02X}' for v in reserved[5])} "
            f"| {', '.join(f'0x{v:02X}' for v in reserved[7])} "
            f"| 0x{status6['min']:02X}–0x{status6['max']:02X} ({status6['mean']:.1f}) "
            f"| {status6['changes']} | {corr_text} |"
        )
    lines.extend([
        "",
        "Per-bit activity of status `[6]` (fraction of frames with the bit set):",
        "",
        "| capture | bit7 | bit6 | bit5 | bit4 | bit3 | bit2 | bit1 | bit0 |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|",
    ])
    for analysis in analyses:
        status6 = analysis.extra.get("status6")
        if not status6:
            continue
        fractions = list(reversed(status6["bit_fractions"]))  # bit7 first
        cells = " | ".join(f"{value:.2f}" for value in fractions)
        lines.append(f"| `{analysis.name}` | {cells} |")
    lines.extend([
        "",
        "Observations:",
        "",
        "* `[6]` is `0x00` in the boot capture and while the machine is idle, then "
        "jumps to roughly `0x09`–`0x13` while running. The lowest bits toggle "
        "frequently (sensor/ADC dither or a slow tach), the upper bits change "
        "slowly.",
        "* Within a capture `[6]` steps away from `0x00` when the machine starts "
        "and then drifts slowly. The sign of its correlation with temperature "
        "differs between captures (e.g. positive in `initial_heat`, where the "
        "series rises from zero at drum start; negative later as the drum heats), "
        "and there is no single mapping across captures: `heat_to_100c` (fan 20, "
        "63–102 °C) sits at `0x0D`, `preheat_to_roast` (fan 20, ~161 °C) at "
        "`0x0A`, `off-cooling` (fan 100, 74–82 °C) at `0x09`. That is consistent "
        "with an auxiliary analog/status quantity (for example a second sensor, "
        "motor current or a tacho count), not with an echo of heat, fan, state or "
        "mode.",
        "* `main.cpp` does not parse `[6]`, so this is new information. It does "
        "not change the temperature decode (which uses `[2]/[3]` only).",
        "",
    ])
    return lines


def render_discrepancies(analyses: Sequence[CaptureAnalysis]) -> list:
    modes = set()
    states = set()
    nibbles = set()
    for analysis in analyses:
        modes.update(c.mode for c in analysis.control_frames)
        states.update(c.state_code for c in analysis.control_frames)
        nibbles.update(c.family_nibble for c in analysis.control_frames)
    boot_warnings = [
        warning for analysis in analyses for warning in analysis.warnings
        if "samplerate" in warning
    ]
    rate_notes = []
    for analysis in analyses:
        for channel in analysis.channels:
            rate_notes.append(
                f"`{analysis.name}` {channel.probe}: "
                f"{fmt_rate(analysis.capture.metadata.samplerate)} metadata, "
                f"{channel.samples_per_bit:.3f} samples/bit → "
                f"{fmt_rate(channel.effective_samplerate)}"
            )
            break
    lines = [
        "## Documentation discrepancies and open questions",
        "",
        "* **`[6]` is a mode, not a drum value.** Captures show "
        f"{', '.join(f'0x{value:02X}' for value in sorted(modes))}, including "
        "`0x00` with `fan = 20` and `0x01` with `fan = 100`, contradicting "
        "\"`0x02` while fan > 0, else the drum value\". The drum/cooler role is "
        "likely encoded in this byte, but the captures cannot separate an enum "
        "from a bit-field.",
        "* **State `0x1` is undocumented** and appears in `preheat_to_roast` at "
        "~161 °C with heat 0; the state table in the docs and the "
        "`RoasterState` enum stop at `0x0/0x5/0x6/0x8/0xE`. Observed states: "
        + ", ".join(f"0x{value:X}" for value in sorted(states)) + ".",
        "* **Family nibbles `0x60`/`0x70`** are used in cooling captures and are "
        "not in the prose table of `docs/cubean_wire_protocol.md`, although "
        "`classify_temperature_family()` already accepts them. The captures show "
        "the nibble is a bit-field: bit 4 = HIGH range, bit 5 = running, "
        "bit 6 = cooling. Observed nibbles: "
        + ", ".join(f"0x{value:02X}" for value in sorted(nibbles)) + ".",
        "* **Status `[6]` is not reserved** (see the section above); the docs say "
        "status `[4]`–`[7]` are unused and that the firmware only reads "
        "`[2]/[3]`.",
        "* **Frame pacing is 100 ms**, not the \"~200 ms (at most every ~250 ms)\" "
        "stated in `docs/cubean_wire_protocol.md`: control frames are 100 ms "
        "apart and each is answered by a status frame after the request's "
        "11-byte transmission time (~11.5 ms).",
        "* **Sample-rate metadata is trustworthy here.** The boot capture is "
        "50 kHz and still 9600 baud (5.208 samples/bit); the other captures are "
        "20 kHz (2.083 samples/bit). The tool validates the metadata rate against "
        "the waveform and falls back to the run-length/frame-score estimate only "
        "when they disagree: "
        + "; ".join(rate_notes)
        + ("; warnings: " + "; ".join(boot_warnings) if boot_warnings else "")
        + ".",
        "* **No door-open bit was found.** The drop capture changes only the "
        "state nibble (`0x6` → `0xE`) and later the heat setpoint; see the door "
        "section for the suggested disambiguation capture.",
        "",
    ]
    return lines
def render_field_map(analyses: Sequence[CaptureAnalysis]) -> list:
    control = [c for analysis in analyses for c in analysis.control_frames]
    status = [s for analysis in analyses for s in analysis.status_frames]

    def values(items, getter) -> str:
        return ", ".join(f"0x{value:02X}" for value in sorted({getter(item) for item in items})) or "—"

    bad_control = sum(len(a.control_channel.bad_frames) for a in analyses if a.control_channel)
    bad_status = sum(len(a.status_channel.bad_frames) for a in analyses if a.status_channel)
    raws = sorted({s.raw for s in status})
    raw_text = (
        f"{len(raws)} distinct values, {raws[0]}–{raws[-1]}" if raws else "—"
    )
    lines = [
        "## Field map against the documentation and source",
        "",
        "Sources: `docs/cubean_wire_protocol.md`, "
        "`docs/spec_cubean_wire_protocol.md`, "
        "`components/cubean_uart_interface/include/cubean_protocol.hpp`, "
        "`components/cubean_metric_handler/src/cubean_metric_handler.cpp` and "
        "`README.md`.",
        "",
        "| direction | byte | bits | documented meaning | observed | verdict |",
        "|---|---|---|---|---|---|",
        f"| control | [0]/[1] | 8 | start `FE EF` | {values(control, lambda c: c.frame.data[0])} / "
        f"{values(control, lambda c: c.frame.data[1])} | confirmed |",
        f"| control | [2] | 8 | air filter level 1–5 | {values(control, lambda c: c.filter_level)} "
        "| confirmed (`0x00` only in the boot init frame) |",
        f"| control | [3] | 8 | reserved, `0x00` | {values(control, lambda c: c.frame.data[3])} | confirmed |",
        f"| control | [4] | 8 | heat power 0–100 | {values(control, lambda c: c.heat)} | confirmed |",
        f"| control | [5] | 8 | fan speed 0–100 | {values(control, lambda c: c.fan)} | confirmed |",
        f"| control | [6] | 8 | mode/drum (`0x02` while fan > 0, else drum) "
        f"| {values(control, lambda c: c.mode)} | expanded: `0x00` stopped, `0x01` cooling, "
        "`0x02` roast; not a fan echo |",
        f"| control | [7] high | 4 | temperature family (0x20 LOW / 0x30 HIGH) "
        f"| {values(control, lambda c: c.family_nibble)} | expanded: bit 4 = range, "
        "bit 5 = running, bit 6 = cooling; `0x60/0x70` used in cooling |",
        f"| control | [7] low | 4 | roaster state 0/5/6/8/E "
        f"| {values(control, lambda c: c.state_code)} | expanded: `0x1` undocumented; "
        "`0x0` gates the heater |",
        f"| control | [8]/[9] | 8 | markers `AA 55` | {values(control, lambda c: c.frame.data[8])} / "
        f"{values(control, lambda c: c.frame.data[9])} | confirmed |",
        f"| control | [10] | 8 | checksum | {len(control)} frames, {bad_control} bad candidates "
        "| confirmed |",
        f"| status | [0]/[1] | 8 | start `FE EF` | {values(status, lambda s: s.frame.data[0])} / "
        f"{values(status, lambda s: s.frame.data[1])} | confirmed |",
        f"| status | [2]/[3] | 16 (12 used) | temperature raw, big-endian | "
        f"{raw_text} | confirmed: needs the family nibble |",
        f"| status | [4] | 8 | unused | {values(status, lambda s: s.frame.data[4])} | confirmed unused |",
        f"| status | [5] | 8 | unused | {values(status, lambda s: s.frame.data[5])} | confirmed unused |",
        f"| status | [6] | 8 | unused / not parsed | {values(status, lambda s: s.frame.data[6])} "
        "| **new**: varies while running (see reserved-bytes section) |",
        f"| status | [7] | 8 | unused on roaster stream | {values(status, lambda s: s.frame.data[7])} "
        "| confirmed unused |",
        f"| status | [8]/[9] | 8 | markers `AA 55` | {values(status, lambda s: s.frame.data[8])} / "
        f"{values(status, lambda s: s.frame.data[9])} | confirmed |",
        f"| status | [10] | 8 | checksum | {len(status)} frames, {bad_status} bad candidates "
        "| confirmed |",
        "",
    ]
    return lines
def intent_verdict(analysis: CaptureAnalysis) -> str:
    name = analysis.name.lower()
    temp = analysis.extra.get("temp")
    if not temp:
        return "no valid frames"
    if "heat_to_100c" in name:
        return (f"reaches {temp['max']:.1f} °C ("
                f"{'matches' if abs(temp['max'] - 100.0) <= 5 else 'differs from'} ~100 °C)")
    if "off-cooling" in name:
        return (f"cools {temp['first']:.1f} → {temp['last']:.1f} °C ("
                f"{'matches' if temp['first'] > temp['last'] else 'does not match'} 80→70 °C)")
    if "initial_heat" in name:
        return f"heats {temp['first']:.1f} → {temp['last']:.1f} °C"
    if "preheat" in name:
        return f"starts at {temp['first']:.1f} °C, heat applied at the state change"
    if "roast_to_cool" in name:
        return f"{temp['first']:.1f} → {temp['last']:.1f} °C, state 0x6 → 0xE"
    if "bootup" in name:
        return "machine idle (state 0x0, mode 0x00) around panel boot"
    return "—"


def intent_notes(analysis: CaptureAnalysis) -> list:
    name = analysis.name.lower()
    notes = []
    temp = analysis.extra.get("temp")
    if analysis.control_frames:
        first_control = analysis.control_frames[0]
        notes.append(
            f"first control frame at {first_control.frame.time_s:.3f} s "
            f"(`{first_control.frame.hex()}`)"
        )
    if analysis.status_frames:
        first_status = analysis.status_frames[0]
        notes.append(
            f"first status frame at {first_status.frame.time_s:.3f} s "
            f"(`{first_status.frame.hex()}`)"
        )
    if "bootup" in name and analysis.control_frames:
        states = sorted({c.state_code for c in analysis.control_frames})
        modes = sorted({c.mode for c in analysis.control_frames})
        extra = ""
        if temp and abs(temp["last"] - temp["first"]) < 1.0:
            extra = ", heat setpoint present but no temperature rise"
        notes.append(
            "boot capture: state "
            + ", ".join(f"0x{value:X}" for value in states)
            + ", mode "
            + ", ".join(f"0x{value:02X}" for value in modes)
            + extra
        )
        first = analysis.control_frames[0]
        if first.frame.data[2] == 0 and first.frame.data[4] == 0:
            notes.append(
                "the first control frame is an all-zero initialisation frame "
                f"(`{first.frame.hex()}`); real setpoints follow one frame later"
            )
    if analysis.extra.get("state_changes"):
        notes.append(
            "state change(s): "
            + "; ".join(
                f"{c.frame.time_s:.2f} s 0x{c.state_code:X}"
                for c in analysis.extra["state_changes"]
            )
        )
    if analysis.extra.get("mode_changes"):
        notes.append(
            "mode change(s): "
            + "; ".join(
                f"{c.frame.time_s:.2f} s 0x{c.mode:02X}"
                for c in analysis.extra["mode_changes"]
            )
        )
    if temp:
        notes.append(
            f"temperature {temp['first']:.1f} → {temp['last']:.1f} °C "
            f"(min {temp['min']:.1f}, max {temp['max']:.1f})"
        )
    if analysis.extra.get("drop_event"):
        event = analysis.extra["drop_event"]
        notes.append(
            f"drop-like state change 0x{event['previous_state']:X} → 0xE at "
            f"{event['time_s']:.2f} s"
        )
    return notes
def render_capture(analysis: CaptureAnalysis) -> list:
    control_interval = analysis.extra.get("control_interval_s")
    status_interval = analysis.extra.get("status_interval_s")
    lag = analysis.extra.get("lag_median_s")
    lines = [
        f"## Capture: `{analysis.name}`",
        "",
        f"**Filename claim:** {intent_verdict(analysis)}",
        "",
        "| property | value |",
        "|---|---|",
        f"| file | `{analysis.capture.path}` |",
        f"| SigRok metadata | {analysis.capture.metadata.describe()} |",
        f"| chunks | {', '.join(analysis.capture.chunks)} |",
        f"| duration | {analysis.duration_s:.2f} s |",
        f"| control interval | {control_interval:.4f} s |" if control_interval else "| control interval | — |",
        f"| status interval | {status_interval:.4f} s |" if status_interval else "| status interval | — |",
        f"| control→status lag | {lag * 1000:.2f} ms |" if lag is not None else "| control→status lag | — |",
        "",
        "| probe | direction | transitions | samples/bit | effective rate | bytes | frames | unframed | framing errors | bad frames |",
        "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for channel in analysis.channels:
        lines.append(
            f"| {channel.probe} | {channel.direction or '?'} | {channel.transitions} "
            f"| {channel.samples_per_bit:.3f} | {fmt_rate(channel.effective_samplerate)} "
            f"| {len(channel.decoded_bytes)} | {channel.frame_count} "
            f"| {channel.unframed_bytes} "
            f"| {channel.framing_errors} | {len(channel.bad_frames)} |"
        )
    lines.append("")
    if analysis.warnings:
        lines.append("**Decode warnings**")
        lines.append("")
        lines.extend(f"* {warning}" for warning in analysis.warnings)
        lines.append("")

    transitions = analysis.extra.get("control_transitions", [])
    if transitions:
        lines.extend([
            "### Control transactions (changes only)",
            "",
            "| time (s) | frame | filter | heat | fan | mode | family | state |",
            "|---:|---|---:|---:|---:|---|---|---|",
        ])
        lines.extend(control_row(control) for control in transitions)
        lines.append("")

    temp = analysis.extra.get("temp")
    if temp:
        lines.extend([
            "### Temperature and status",
            "",
            f"* raw temperature: {temp['first_raw']} → {temp['last_raw']}",
            f"* decoded: {temp['first']:.1f} → {temp['last']:.1f} °C "
            f"(min {temp['min']:.1f}, max {temp['max']:.1f})",
        ])
        switches = analysis.extra.get("temp_switches", [])
        if switches:
            lines.append("* family hand-off(s):")
            for switch in switches:
                lines.append(
                    f"  * {switch['time_s']:.2f} s: raw {switch['raw_before']} → "
                    f"{switch['raw_after']}, {switch['temp_before']:.1f} → "
                    f"{switch['temp_after']:.1f} °C, "
                    f"{switch['family_before']} → {switch['family_after']}"
                )
        status6 = analysis.extra.get("status6")
        if status6:
            lines.append(
                f"* status `[6]`: 0x{status6['min']:02X}–0x{status6['max']:02X} "
                f"(mean {status6['mean']:.1f}, {status6['changes']} changes)"
            )
        lines.append("")

    notes = intent_notes(analysis)
    if notes:
        lines.append("### Notes")
        lines.append("")
        lines.extend(f"* {note}" for note in notes)
        lines.append("")
    return lines
def render_bit_appendix(analyses: Sequence[CaptureAnalysis], max_frames: int) -> list:
    if max_frames <= 0:
        return []
    lines = [
        "## Bit-level appendix",
        "",
        "Each byte is transmitted as ten bit cells: start = 0, eight data bits "
        "LSB-first, stop = 1. First the per-byte bit activity across the whole "
        "capture (fraction of frames with the bit set), then the sampled cells of "
        "the first frames.",
        "",
    ]
    for analysis in analyses:
        channels = [c for c in analysis.channels if c.frames]
        if not channels:
            continue
        lines.extend([f"### `{analysis.name}`", ""])
        for channel in channels:
            lines.extend([
                f"**{channel.probe} ({channel.direction}) bit activity**",
                "",
                "| byte | bit7 | bit6 | bit5 | bit4 | bit3 | bit2 | bit1 | bit0 |",
                "|---|---:|---:|---:|---:|---:|---:|---:|---:|",
            ])
            for byte in range(2, 8):
                values = [frame.data[byte] for frame in channel.frames]
                fractions = list(reversed(bit_fractions(values)))
                cells = " | ".join(f"{value:.2f}" for value in fractions)
                lines.append(f"| [{byte}] | {cells} |")
            lines.append("")
            for frame in channel.frames[:max_frames]:
                lines.append(
                    f"**{channel.probe} ({channel.direction}) frame** "
                    f"`{frame.hex()}` at {frame.time_s:.3f} s"
                )
                lines.append("")
                lines.append("| byte | start | b0 | b1 | b2 | b3 | b4 | b5 | b6 | b7 | stop | hex |")
                lines.append("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
                for index, cells in enumerate(frame.bit_cells):
                    padded = list(cells) + [0] * (10 - len(cells))
                    cells_text = " | ".join(str(bit) for bit in padded)
                    lines.append(
                        f"| [{index}] | {cells_text} | 0x{frame.data[index]:02X} |"
                    )
                lines.append("")
    return lines


def render_summary(analyses: Sequence[CaptureAnalysis]) -> list:
    total_control = sum(len(a.control_frames) for a in analyses)
    total_status = sum(len(a.status_frames) for a in analyses)
    bad = sum(len(c.bad_frames) for a in analyses for c in a.channels)
    unframed = sum(c.unframed_bytes for a in analyses for c in a.channels)
    switches = sum(len(a.extra.get("temp_switches", [])) for a in analyses)
    modes = sorted({c.mode for a in analyses for c in a.control_frames})
    states = sorted({c.state_code for a in analyses for c in a.control_frames})
    return [
        "## Summary",
        "",
        f"* Decoded {len(analyses)} SigRok captures: {total_control} control and "
        f"{total_status} status transactions, {bad} checksum-failed candidates, "
        f"{unframed} bytes outside frames.",
        f"* Field values seen: control `[6]` = "
        f"{', '.join(f'0x{value:02X}' for value in modes)}; state = "
        f"{', '.join(f'0x{value:X} {state_name(value)}' for value in states)}.",
        f"* The temperature range hand-off (~80 °C) was captured {switches} "
        "time(s). The panel's family nibble leads the roaster's raw range change "
        "by ~0.4 s, so the firmware's 50 °C continuity guard is required.",
        "* Temperature is a 12-bit raw ADC code in status `[2]/[3]`, decoded "
        "with LOW/HIGH curves selected by panel `[7]` bit 4.",
        "* Control `[6]` is a mode (0 stopped, 1 cooling, 2 roast), not a fan "
        "echo or a plain drum value.",
        "* No door-open bit was found; the drop-like event only changes the "
        "state nibble to `0xE`.",
        "",
    ]
def render_report(analyses: Sequence[CaptureAnalysis], args: argparse.Namespace) -> str:
    lines = [
        "# Cubean roaster UART protocol — analysis of SigRok logic captures",
        "",
        "Generated by `utilities/protocol_reverse_engineering/analyze_sigrok_capture.py`.",
        "Sources: `docs/cubean_wire_protocol.md`, "
        "`docs/spec_cubean_wire_protocol.md`, "
        "`components/cubean_uart_interface`, `components/cubean_metric_handler`, "
        "`README.md`.",
        "",
    ]
    lines.extend(render_summary(analyses))
    lines.extend(render_dataset(analyses))
    lines.extend(render_method())
    lines.extend(render_global_summary(analyses))
    lines.extend(render_field_map(analyses))
    lines.extend(render_temperature_section(analyses))
    lines.extend(render_state_section(analyses))
    lines.extend(render_mode_section(analyses))
    lines.extend(render_door_section(analyses))
    lines.extend(render_status_reserved_section(analyses))
    lines.extend(render_discrepancies(analyses))
    lines.append("## Per-capture analysis")
    lines.append("")
    for analysis in analyses:
        lines.extend(render_capture(analysis))
    lines.extend(render_bit_appendix(analyses, args.bits))
    lines.extend([
        "## Reproduction",
        "",
        "```sh",
        "python3 utilities/protocol_reverse_engineering/analyze_sigrok_capture.py --self-test",
        "python3 utilities/protocol_reverse_engineering/analyze_sigrok_capture.py \\",
        "  utilities/protocol_reverse_engineering/cubean_roaster_engineering \\",
        f"  --report {args.report} --csv {args.csv or 'analysis/frames.csv'}",
        "```",
        "",
    ])
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Output writers
# ---------------------------------------------------------------------------
CSV_COLUMNS = [
    "capture", "direction", "frame_index", "time_s", "raw_hex", "stop_ok",
    "filter", "heat", "fan", "mode", "family_nibble", "family", "state_code",
    "state", "temp_raw", "temp_low_c", "temp_high_c", "temp_poly3_c",
    "temp_family", "temp_source", "temp_c", "res4", "res5", "res6", "res7",
]


def write_csv(path: Path, analyses: Sequence[CaptureAnalysis]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(CSV_COLUMNS)
        for analysis in analyses:
            for index, control in enumerate(analysis.control_frames):
                writer.writerow([
                    analysis.name, "control", index,
                    f"{control.frame.time_s:.4f}", control.frame.hex(),
                    int(control.frame.stop_ok),
                    control.filter_level, control.heat, control.fan,
                    f"0x{control.mode:02X}", f"0x{control.family_nibble:02X}",
                    control.family or "unknown", f"0x{control.state_code:X}",
                    control.state,
                    "", "", "", "", "", "", "",
                    "", "", "", "",
                ])
            for index, status in enumerate(analysis.status_frames):
                writer.writerow([
                    analysis.name, "status", index,
                    f"{status.frame.time_s:.4f}", status.frame.hex(),
                    int(status.frame.stop_ok),
                    "", "", "", "", "", "", "", "",
                    status.raw, f"{status.low_c:.3f}", f"{status.high_c:.3f}",
                    f"{status.poly3_c:.3f}", status.family, status.family_source,
                    f"{status.temp_c:.3f}",
                    f"0x{status.res[0]:02X}", f"0x{status.res[1]:02X}",
                    f"0x{status.res[2]:02X}", f"0x{status.res[3]:02X}",
                ])
def analysis_to_dict(analysis: CaptureAnalysis) -> dict:
    extra = analysis.extra
    return {
        "capture": analysis.name,
        "metadata": {
            "samplerate": analysis.capture.metadata.samplerate,
            "unitsize": analysis.capture.metadata.unitsize,
            "probes": analysis.capture.metadata.probes,
            "sigrok_version": analysis.capture.metadata.version,
            "chunks": analysis.capture.chunks,
        },
        "duration_s": analysis.duration_s,
        "channels": [
            {
                "probe": channel.probe,
                "direction": channel.direction,
                "samples_per_bit": channel.samples_per_bit,
                "effective_samplerate": channel.effective_samplerate,
                "transitions": channel.transitions,
                "decoded_bytes": len(channel.decoded_bytes),
                "frames": channel.frame_count,
                "unframed_bytes": channel.unframed_bytes,
                "framing_errors": channel.framing_errors,
                "bad_frames": len(channel.bad_frames),
            }
            for channel in analysis.channels
        ],
        "intervals": {
            "control_s": extra.get("control_interval_s"),
            "status_s": extra.get("status_interval_s"),
            "control_to_status_s": extra.get("lag_median_s"),
        },
        "control_transitions": [
            {
                "time_s": control.frame.time_s,
                "frame": control.frame.hex(),
                "filter": control.filter_level,
                "heat": control.heat,
                "fan": control.fan,
                "mode": control.mode,
                "family_nibble": control.family_nibble,
                "family": control.family,
                "state": control.state_code,
                "state_name": control.state,
            }
            for control in extra.get("control_transitions", [])
        ],
        "temperature": extra.get("temp"),
        "temperature_by_state": extra.get("temp_by_state"),
        "temperature_switches": extra.get("temp_switches"),
        "status_byte6": {
            key: value for key, value in (extra.get("status6") or {}).items()
            if key != "values"
        },
        "reserved_bytes": extra.get("reserved_bytes"),
        "drop_event": extra.get("drop_event"),
        "warnings": analysis.warnings,
    }


def write_json(path: Path, analyses: Sequence[CaptureAnalysis]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "generated_by": "analyze_sigrok_capture.py",
        "captures": [analysis_to_dict(analysis) for analysis in analyses],
    }
    path.write_text(json.dumps(payload, indent=2), encoding="utf-8")


# ---------------------------------------------------------------------------
# Self test
# ---------------------------------------------------------------------------
def _synth_uart_bytes(data: bytes, samples_per_bit: int = 4) -> bytes:
    """Build an idle-high 8N1 bit stream (for decode_uart round-trip tests)."""
    bits = [1] * samples_per_bit * 2
    for value in data:
        bits.extend([0] * samples_per_bit)  # start
        for k in range(8):
            bits.extend([(value >> k) & 1] * samples_per_bit)
        bits.extend([1] * samples_per_bit)  # stop
    bits.extend([1] * samples_per_bit * 2)
    return bytes(bits)


def run_self_test() -> int:
    checks = []

    documented = bytes.fromhex("FE EF 05 00 08 03 02 25 AA 55 23")
    checks.append(("documented checksum example", checksum_ok(list(documented))))
    checks.append(("bad checksum rejected",
                   not checksum_ok(list(documented[:-1] + bytes([documented[-1] ^ 0xFF])))))
    checks.append(("LOW curve at raw 1820 ≈ 80 °C", abs(temp_low_c(1820) - 80.0) < 0.2))
    checks.append(("HIGH curve at raw 3797 ≈ 80 °C", abs(temp_high_c(3797) - 80.0) < 0.2))
    checks.append(("LOW curve at raw 3682 ≈ 18 °C", abs(temp_low_c(3682) - 18.1) < 0.3))
    checks.append(("HIGH curve at raw 3682 ≈ 92 °C", abs(temp_high_c(3682) - 92.0) < 0.5))
    checks.append(("family 0x20/0x60 LOW", family_name(0x20) == "LOW" and family_name(0x60) == "LOW"))
    checks.append(("family 0x30/0x70 HIGH", family_name(0x30) == "HIGH" and family_name(0x70) == "HIGH"))
    checks.append(("state names", state_name(0x5) == "Active" and state_name(0xE) == "BeanCoolingHighTemp"))
    checks.append(("state 0x1 is reported as unknown", "unknown" in state_name(0x1)))

    payload = bytes.fromhex("FEEF050064140225AA5590")
    decoded, framing_errors = decode_uart(_synth_uart_bytes(payload), 4.0)
    checks.append(("UART round-trip", bytes(byte.value for byte in decoded) == payload
                   and framing_errors == 0))
    frames, bad = assemble_frames(decoded, 1000.0)
    checks.append(("frame assembly from round-trip", len(frames) == 1 and not bad))

    failures = 0
    for label, passed in checks:
        print(f"{'PASS' if passed else 'FAIL'}: {label}")
        failures += 0 if passed else 1
    print(f"{len(checks) - failures}/{len(checks)} checks passed")
    return 0 if failures == 0 else 1
# ---------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------
def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Decode Cubean roaster SigRok logic captures into UART "
                    "transactions and protocol fields.",
    )
    parser.add_argument(
        "captures", nargs="*",
        help="SigRok .sr files or directories (default: the bundled "
             "cubean_roaster_engineering folder)",
    )
    parser.add_argument(
        "--report", default=str(DEFAULT_ANALYSIS_DIR / "cubean_roaster_capture_analysis.md"),
        help="Markdown report path (default: %(default)s)",
    )
    parser.add_argument(
        "--csv", default=str(DEFAULT_ANALYSIS_DIR / "frames.csv"),
        help="per-frame CSV path (default: %(default)s)",
    )
    parser.add_argument("--json", default=None, help="optional JSON summary path")
    parser.add_argument("--no-report", action="store_true", help="skip the Markdown report")
    parser.add_argument("--no-csv", action="store_true", help="skip the CSV")
    parser.add_argument("--baud", type=float, default=PROTOCOL_BAUD,
                        help="protocol baud rate (default 9600)")
    parser.add_argument("--samples-per-bit", type=float, default=None,
                        help="override the auto-detected samples per bit")
    parser.add_argument("--samplerate", type=float, default=None,
                        help="override the effective sample rate used for timestamps")
    parser.add_argument("--map", default=None, metavar="PROBE=DIR,...",
                        help="force directions, e.g. D0=control,D1=status")
    parser.add_argument("--family-ttl", type=float, default=2.0,
                        help="seconds a panel family nibble stays authoritative (default 2.0)")
    parser.add_argument("--bits", type=int, default=1,
                        help="bit-level example frames per channel (0 disables, default 1)")
    parser.add_argument("--probes", default=None,
                        help="comma-separated probes to decode (default: all in metadata)")
    parser.add_argument("--self-test", action="store_true",
                        help="run checksum/UART/curve self tests and exit")
    parser.add_argument("--quiet", action="store_true", help="suppress progress output")
    return parser


def collect_capture_paths(entries: Sequence[str]) -> list:
    if not entries:
        entries = [str(DEFAULT_CAPTURE_DIR)]
    paths = []
    for entry in entries:
        path = Path(entry)
        if path.is_dir():
            paths.extend(sorted(path.glob("*.sr")))
        elif path.is_file():
            paths.append(path)
        else:
            raise SystemExit(f"no such capture or directory: {entry}")
    if not paths:
        raise SystemExit("no .sr captures found")
    return paths


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    if args.self_test:
        return run_self_test()

    if args.probes:
        args.probes = {probe.strip().upper() for probe in args.probes.split(",") if probe.strip()}

    paths = collect_capture_paths(args.captures)
    analyses = []
    for path in paths:
        if not args.quiet:
            print(f"analysing {path.name} ...", file=sys.stderr)
        analyses.append(analyze_capture(path, args))

    if not args.no_report:
        report_path = Path(args.report)
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(render_report(analyses, args), encoding="utf-8")
        print(f"report: {report_path}")
    if not args.no_csv:
        csv_path = Path(args.csv)
        write_csv(csv_path, analyses)
        print(f"csv:    {csv_path}")
    if args.json:
        json_path = Path(args.json)
        write_json(json_path, analyses)
        print(f"json:   {json_path}")

    for analysis in analyses:
        temp = analysis.extra.get("temp")
        temp_text = (
            f"{temp['first']:.1f} → {temp['last']:.1f} °C" if temp else "no temperature"
        )
        states = sorted({c.state_code for c in analysis.control_frames})
        state_text = ", ".join(f"0x{code:X}" for code in states) or "none"
        print(
            f"{analysis.name}: {len(analysis.control_frames)} control / "
            f"{len(analysis.status_frames)} status frames, {temp_text}, states {state_text}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
