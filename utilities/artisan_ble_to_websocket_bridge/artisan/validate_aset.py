#!/usr/bin/env python3
"""Structurally validate the Artisan 5 machine profile shipped with the bridge.

Artisan parses .aset files with QSettings(IniFormat). This script cannot run
Artisan, but it catches the mistakes that made earlier profiles unreadable:
missing sections/keys, wrong channel-list lengths, wrong device id, and wrong
quantifier sources. Run it before packaging.
"""

from __future__ import annotations

import configparser
import sys
from pathlib import Path

EXPECTED_SECTIONS = [
    "General",
    "Device",
    "ExtraComm",
    "WebSocket",
    "ExtraDev",
    "events",
    "ExtraEventButtons",
    "Quantifiers",
    "Sliders",
    "RoC",
    "Style",
    "MachineSetup",
]

EXPECTED_WS_KEYS = [
    "host",
    "port",
    "path",
    "compression",
    "id_node",
    "machine_node",
    "command_node",
    "data_node",
    "request_data_command",
    "channel_nodes",
    "channel_modes",
    "channel_requests",
]


def split_list(value: str) -> list[str]:
    return [item.strip() for item in value.split(",")]


def _unescape_qsettings(text: str) -> bytes:
    """Decode the backslash escapes QSettings uses inside @Variant(...)."""
    out = bytearray()
    i = 0
    while i < len(text):
        char = text[i]
        if char != "\\":
            out.extend(char.encode("ascii"))
            i += 1
            continue
        i += 1
        if i >= len(text):
            break
        esc = text[i]
        if esc == "x":
            j = i + 1
            digits = ""
            while j < len(text) and len(digits) < 2 and text[j] in "0123456789abcdefABCDEF":
                digits += text[j]
                j += 1
            out.append(int(digits, 16) & 0xFF)
            i = j
        elif esc in "01234567":
            j = i
            digits = ""
            while j < len(text) and len(digits) < 3 and text[j] in "01234567":
                digits += text[j]
                j += 1
            out.append(int(digits, 8) & 0xFF)
            i = j
        elif esc == "n":
            out.append(0x0A)
            i += 1
        elif esc == "r":
            out.append(0x0D)
            i += 1
        elif esc == "t":
            out.append(0x09)
            i += 1
        elif esc == "b":
            out.append(0x08)
            i += 1
        elif esc == "f":
            out.append(0x0C)
            i += 1
        elif esc == "\\":
            out.append(0x5C)
            i += 1
        else:
            out.extend(("\\" + esc).encode("ascii"))
            i += 1
    return bytes(out)


def decode_variant_list(value: str) -> list[str] | None:
    """Decode a QSettings @Variant(QStringList) value."""
    text = value.strip()
    if not (text.startswith("@Variant(") and text.endswith(")")):
        return None
    raw = _unescape_qsettings(text[len("@Variant(") : -1])
    if len(raw) < 8:
        return None
    count = int.from_bytes(raw[4:8], "big")
    pos = 8
    items: list[str] = []
    for _ in range(count):
        if pos + 4 > len(raw):
            return None
        kind = int.from_bytes(raw[pos : pos + 4], "big")
        pos += 4
        if kind != 10:  # QVariant::String
            return None
        if pos + 4 > len(raw):
            return None
        size = int.from_bytes(raw[pos : pos + 4], "big")
        pos += 4
        chunk = raw[pos : pos + size]
        pos += size
        if len(chunk) != size:
            return None
        try:
            items.append(chunk.decode("utf-16-be"))
        except UnicodeDecodeError:
            return None
    return items


def list_value(value: str, key: str, problems: list[str]) -> list[str]:
    """Return a list the way Artisan's toList()/toStringList() would see it."""
    text = value.strip()
    if not text:
        return []
    if text.startswith("@Variant("):
        decoded = decode_variant_list(text)
        if decoded is None:
            problems.append(f"{key}: cannot decode @Variant(QStringList) value")
            return []
        return [item.strip() for item in decoded]
    if "," not in text:
        problems.append(
            f"{key}: a single scalar is read by Qt as a string and Artisan's toList() splits it into characters; "
            "one-element lists must use @Variant(...)"
        )
        return [text]
    return split_list(text)


def validate(path: Path) -> list[str]:
    problems: list[str] = []

    parser = configparser.ConfigParser(interpolation=None, strict=False)
    parser.optionxform = str
    try:
        text = path.read_text(encoding="utf-8")
        # Artisan/QSettings allows root-level keys before the first section (e.g.
        # controlsflags). configparser does not, so expose them as a synthetic
        # section without changing the real file.
        parser.read_string("[__root__]\n" + text, source=str(path))
    except OSError as exc:
        return [f"cannot read {path}: {exc}"]

    for name in EXPECTED_SECTIONS:
        if not parser.has_section(name):
            problems.append(f"missing section [{name}]")

    if problems:
        return problems

    general = parser["General"]
    device = parser["Device"]
    extracomm = parser["ExtraComm"]
    ws = parser["WebSocket"]
    extra = parser["ExtraDev"]
    events = parser["events"]
    quant = parser["Quantifiers"]
    sliders = parser["Sliders"]
    machine = parser["MachineSetup"]
    extra_buttons = parser["ExtraEventButtons"]
    roc = parser["RoC"]
    style = parser["Style"]
    root = parser["__root__"]

    controls = list_value(root.get("controlsflags", ""), "controlsflags", problems)
    if controls != ["1", "1", "1"]:
        problems.append(f"root controlsflags must be 1,1,1 to show Controls, got {controls}")
    readings = list_value(root.get("readingslcdsflags", ""), "readingslcdsflags", problems)
    if len(readings) != 3:
        problems.append(f"root readingslcdsflags has {len(readings)} entries, expected 3")
    for key, expected in (
        ("ETcurve", "false"),
        ("ETlcd", "false"),
        ("BTcurve", "true"),
        ("BTlcd", "true"),
    ):
        if root.get(key) != expected:
            problems.append(f"root {key} must be {expected}, got {root.get(key)!r}")
    if style.get("glow") != "1":
        problems.append("[Style] glow must be 1")
    if roc.get("DeltaET") != "false" or roc.get("DeltaETlcd") != "false":
        problems.append("[RoC] DeltaET and DeltaETlcd must be false")
    for key in (
        "extraeventsactions",
        "extraeventsactionstrings",
        "extraeventstypes",
        "extraeventsvalues",
        "extraeventsvisibility",
        "extraeventslabels",
        "extraeventsdescriptions",
        "extraeventbuttoncolor",
        "extraeventbuttontextcolor",
    ):
        values = list_value(extra_buttons.get(key, ""), f"[ExtraEventButtons] {key}", problems)
        if values:
            problems.append(f"[ExtraEventButtons] {key} must be empty to remove Drum buttons, got {values}")

    if device.get("id") != "111":
        problems.append(f"[Device] id must be 111 (WebSocket), got {device.get('id')!r}")
    if not general.get("roastertype_setup", "").strip():
        problems.append("[General] roastertype_setup is empty")
    if general.get("roastersize_setup_default") != "0.3":
        problems.append("[General] roastersize_setup_default must be 0.3")
    if general.get("roasterheating_setup_default") != "3":
        problems.append("[General] roasterheating_setup_default must be 3 (Electric)")
    if machine.get("capacity") != "0.3":
        problems.append("[MachineSetup] capacity must be 0.3")
    if machine.get("heating_type") != "3":
        problems.append("[MachineSetup] heating_type must be 3 (Electric)")

    for key in EXPECTED_WS_KEYS:
        if key not in ws:
            problems.append(f"[WebSocket] missing key {key}")

    nodes = list_value(ws.get("channel_nodes", ""), "[WebSocket] channel_nodes", problems)
    modes = list_value(ws.get("channel_modes", ""), "[WebSocket] channel_modes", problems)
    requests = list_value(ws.get("channel_requests", ""), "[WebSocket] channel_requests", problems)
    if len(nodes) != 10:
        problems.append(f"[WebSocket] channel_nodes has {len(nodes)} entries, expected 10")
    if len(modes) != 10:
        problems.append(f"[WebSocket] channel_modes has {len(modes)} entries, expected 10")
    if len(requests) != 10:
        problems.append(f"[WebSocket] channel_requests has {len(requests)} entries, expected 10")
    if nodes[:4] != ["beanTemp", "ambientTemp", "heat", "air"]:
        problems.append(f"[WebSocket] first channel_nodes must be beanTemp/ambientTemp/heat/air, got {nodes[:4]}")
    if modes[:2] != ["1", "1"] or modes[2:4] != ["0", "0"]:
        problems.append("[WebSocket] channel_modes must be 1,1,0,0 for the first four channels")
    if requests[2:4] != ["getData", "getData"]:
        problems.append("[WebSocket] channel_requests for heat/air must be getData")
    if ws.get("request_data_command") != "getData":
        problems.append("[WebSocket] request_data_command must be getData")

    devices = list_value(extra.get("extradevices", ""), "[ExtraDev] extradevices", problems)
    if devices != ["112"]:
        problems.append(f"[ExtraDev] extradevices must be exactly [112], got {devices}")
    names1 = list_value(extra.get("extraname1", ""), "[ExtraDev] extraname1", problems)
    names2 = list_value(extra.get("extraname2", ""), "[ExtraDev] extraname2", problems)
    if names1 != ["Heat"]:
        problems.append(f"[ExtraDev] extraname1 must be Heat, got {names1}")
    if names2 != ["Air"]:
        problems.append(f"[ExtraDev] extraname2 must be Air, got {names2}")
    for key in (
        "extrabaudrate",
        "extrabytesize",
        "extracomport",
        "extraparity",
        "extrastopbits",
        "extratimeout",
    ):
        values = list_value(extracomm.get(key, ""), f"[ExtraComm] {key}", problems)
        if len(values) != len(devices):
            problems.append(
                f"[ExtraComm] {key} has {len(values)} entries; Artisan needs one per extra device ({len(devices)})"
            )
    for key in ("extraCurveVisibility1", "extraCurveVisibility2", "extraLCDvisibility1", "extraLCDvisibility2", "extraDelta1", "extraDelta2", "extraFill1", "extraFill2"):
        values = list_value(extra.get(key, ""), f"[ExtraDev] {key}", problems)
        if len(values) != 10:
            problems.append(f"[ExtraDev] {key} has {len(values)} entries, expected 10")

    etypes = list_value(events.get("etypes", ""), "[events] etypes", problems)
    if len(etypes) != 4:
        problems.append(f"[events] etypes has {len(etypes)} entries, expected 4")
    if etypes[:2] != ["Heat", "Air"]:
        problems.append("[events] etypes must start with Heat/Air")
    show_etypes = list_value(events.get("showEtypes", ""), "[events] showEtypes", problems)
    if len(show_etypes) != 5:
        problems.append(
            f"[events] showEtypes has {len(show_etypes)} entries, expected 5 (Artisan's Events dialog reads showEtypes[4])"
        )
    elif any(value.lower() != "false" for value in show_etypes):
        problems.append(f"[events] showEtypes must all be false, got {show_etypes}")
    if events.get("eventsbuttonflag") != "0":
        problems.append("[events] eventsbuttonflag must be 0 (hide the event button bar)")
    mini = list_value(events.get("minieventsflags", ""), "[events] minieventsflags", problems)
    if mini != ["0", "0", "0"]:
        problems.append(f"[events] minieventsflags must be 0,0,0 (hide Events Editor), got {mini}")

    for key in ("quantifieractive", "quantifiersource", "quantifiermin", "quantifiermax", "quantifiercoarse", "eventquantifieraction", "eventquantifierSV"):
        values = list_value(quant.get(key, ""), f"[Quantifiers] {key}", problems)
        if len(values) != 4:
            problems.append(f"[Quantifiers] {key} has {len(values)} entries, expected 4")
    source = list_value(quant.get("quantifiersource", ""), "[Quantifiers] quantifiersource", problems)
    if source[:2] != ["2", "3"]:
        problems.append(f"[Quantifiers] quantifiersource must start with 2,3 (heat, air), got {source}")

    units = list_value(sliders.get("eventsliderunits", ""), "[Sliders] eventsliderunits", problems)
    if len(units) != 4:
        problems.append(f"[Sliders] eventsliderunits has {len(units)} entries, expected 4")
    flags = list_value(sliders.get("eventslidersflags", ""), "[Sliders] eventslidersflags", problems)
    if len(flags) != 3:
        problems.append(f"[Sliders] eventslidersflags has {len(flags)} entries, expected 3")
    slider_visibility = list_value(
        sliders.get("slidervisibilities", ""), "[Sliders] slidervisibilities", problems
    )
    if slider_visibility != ["1", "1", "0", "0"]:
        problems.append(
            f"[Sliders] slidervisibilities must be 1,1,0,0 (show Heat and Air only), got {slider_visibility}"
        )

    return problems


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(f"usage: {Path(argv[0]).name} <profile.aset>", file=sys.stderr)
        return 2

    path = Path(argv[1])
    problems = validate(path)
    if problems:
        for problem in problems:
            print(f"error: {problem}", file=sys.stderr)
        return 1

    print(f"OK: {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
