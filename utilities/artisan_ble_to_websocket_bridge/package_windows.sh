#!/usr/bin/env bash
#
# Build the Windows bridge and stage everything needed on a Windows machine:
#   dist/artisan-ble-to-websocket-bridge-win64/
#     artisan-ble-to-websocket-bridge.exe
#     Machines/Skywalker Cubean/cubean_websocket.aset
#     INSTALL-ARTISAN.txt
#     README.md
#     QUICKSTART.txt
#   dist/artisan-ble-to-websocket-bridge-win64-v<version>.zip
#
# On Linux this uses cargo-xwin; on Windows (Git Bash/MSYS2) it uses cargo.
# The exe is built with +crt-static so it needs no VC++ redistributable.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

TARGET="x86_64-pc-windows-msvc"
VERSION="$(sed -n 's/^version = "\(.*\)"$/\1/p' Cargo.toml | head -n1)"
VERSION="${VERSION:-0.0.0}"
PACKAGE="artisan-ble-to-websocket-bridge-win64"
DIST="$SCRIPT_DIR/dist"
STAGE="$DIST/$PACKAGE"
EXE="$SCRIPT_DIR/target/$TARGET/release/artisan-ble-to-websocket-bridge.exe"
# The Artisan machine profiles live in the repo-wide artisan_config tree, so the
# bridge package ships the same "Skywalker Cubean" folder the firmware uses
# (the file is cubean_websocket.aset here; cubean_serial.aset is the USB-serial
# counterpart and is not part of the BLE/WebSocket bridge package).
PROFILE="$SCRIPT_DIR/../../artisan_config/Machines/Skywalker Cubean/cubean_websocket.aset"
VALIDATOR="$SCRIPT_DIR/artisan/validate_aset.py"

mkdir -p "$DIST"

# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
if ! rustup target list --installed 2>/dev/null | grep -qx "$TARGET"; then
    rustup target add "$TARGET"
fi

export PATH="$HOME/.local/bin:$PATH"

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        echo "Building on Windows with cargo..."
        cargo build --release --target "$TARGET"
        ;;
    *)
        if command -v cargo-xwin >/dev/null 2>&1; then
            echo "Cross-building $TARGET with cargo-xwin..."
            RUSTFLAGS="-C target-feature=+crt-static" \
                cargo xwin build --release --target "$TARGET"
        elif [ -f "$EXE" ]; then
            echo "warning: cargo-xwin not found; reusing existing $EXE" >&2
        else
            echo "error: cargo-xwin not found and no prebuilt exe exists." >&2
            echo "       Install it with: python3 -m pip install --user cargo-xwin" >&2
            exit 1
        fi
        ;;
esac

if [ ! -f "$EXE" ]; then
    echo "error: expected executable not found: $EXE" >&2
    exit 1
fi

if command -v file >/dev/null 2>&1; then
    file "$EXE"
fi

# Validate the Artisan machine profile before packaging it.
if command -v python3 >/dev/null 2>&1; then
    python3 "$VALIDATOR" "$PROFILE"
elif command -v python >/dev/null 2>&1; then
    python "$VALIDATOR" "$PROFILE"
else
    echo "warning: python not found; skipping Artisan profile validation" >&2
fi

# ---------------------------------------------------------------------------
# Stage
# ---------------------------------------------------------------------------
rm -rf "$STAGE"
mkdir -p "$STAGE/Machines/Skywalker Cubean"
cp "$EXE" "$STAGE/artisan-ble-to-websocket-bridge.exe"
cp "$PROFILE" "$STAGE/Machines/Skywalker Cubean/"
cp "$SCRIPT_DIR/README.md" "$STAGE/README.md"

cat > "$STAGE/INSTALL-ARTISAN.txt" <<'EOF'
INSTALLING THE ARTISAN 5 MACHINE PROFILE
========================================

Artisan reads machine profiles from the "Machines" folder next to artisan.exe.
It does NOT have a "Machines -> Import" command, and File -> Load Settings only
accepts full settings files (they must contain a top-level "Mode" key).

1. Locate the Artisan installation folder (the one containing artisan.exe).
2. Copy the provided Machines\Skywalker Cubean folder into <Artisan>\Machines\
   so that you end up with:
       <Artisan>\Machines\Skywalker Cubean\cubean_websocket.aset
   Installing under C:\Program Files may require administrator rights.
3. Restart Artisan.
4. Open the Machines menu and choose:
       Skywalker Cubean -> cubean websocket
   Artisan renders each subfolder of Machines\ as a submenu (here "Skywalker
   Cubean") and each .aset file name without the extension (here
   "cubean websocket"); some versions show the entry as
   "Skywalker Cubean cubean websocket".
5. Verify under Config -> Device that the device is "WebSocket", and in the
   WebSocket tab: Host 127.0.0.1, Port 8765, Path /, Request command getData.
   You should also see the extra device "Heat/Air" and four event sliders whose
   first two are named Heat and Air (Quantifiers 1 and 2). The profile also shows
   the Controls panel, hides the event button bar and Events Editor, shows only
   the Heat/Air slider groups, and sets 0.3 kg / Electric in the machine setup.

If you prefer to configure it manually, use the values in QUICKSTART.txt and the
utility README; the profile is a convenience, not a requirement.

NOTE ON UPDATING AN EARLIER PROFILE
If you previously installed the older "Machines\CuLink\tc4_websocket.aset"
profile, delete that CuLink folder and install this one instead, then restart
Artisan before selecting the machine again. This revision fixes:
  - Controls/sliders/event-editor visibility after machine load
  - the Config -> Events "list index out of range" crash (showEtypes needs 5)
The current profile defines exactly one extra device (112) and one matching
[ExtraComm] entry; an older profile without those sections leaves Artisan's
default three extra devices in place, which causes this error when connecting:
  ERROR: extra devices lengths don't match:
         Extra-Serial= 0 Extra-Devices= 3 Extra-Temp= 3
If the error persists after reselecting the machine, open Artisan's
Config -> Extra Devices dialog, press Reset, then select
Machines -> Skywalker Cubean -> cubean websocket again.

Do NOT use File -> Load Settings on this .aset file: as a machine profile it
intentionally has no "Mode" key, which that path requires.
EOF

cat > "$STAGE/QUICKSTART.txt" <<'EOF'
CuLink TC4 -> Artisan Scope WebSocket bridge (Windows)
======================================================

1. Copy this folder to the Windows PC and keep the files together.

2. Run artisan-ble-to-websocket-bridge.exe (double-click, or from a terminal).
   It prints something like:
     TC4 WebSocket bridge listening on ws://127.0.0.1:8765/
   Leave it running during the roast.

3. Install the Artisan machine profile:
     Copy Machines\Skywalker Cubean into <Artisan installation>\Machines\
     Restart Artisan, then choose
       Machines -> Skywalker Cubean -> cubean websocket.
   See INSTALL-ARTISAN.txt for details and the manual fallback.

   The profile configures:
     Device                WebSocket (id 111)
     Host / Port / Path    127.0.0.1 / 8765 / /
     Request data command  getData
     Nodes                 beanTemp, ambientTemp, heat, air
     Extra device 112      Heat and Air curves
     Quantifiers 1 and 2   record Heat and Air events automatically
     Sliders               Heat and Air only (Drum/Damper hidden)
     Layout                Controls visible; event bar and Events Editor hidden
     Display               ET curve/LCD hidden; event-type display off; Glow on
     Buttons               stale custom Drum ON/OFF buttons removed
     Machine               0.3 kg capacity, Electric heating

4. If no BLE device is found, pass the address:
     artisan-ble-to-websocket-bridge.exe --address F4:12:FA:11:22:33
   To test Artisan without hardware:
     artisan-ble-to-websocket-bridge.exe --dummy
   Full options: artisan-ble-to-websocket-bridge.exe --help   (see also README.md)

The executable is self-contained: no Python, .NET, or VC++ redistributable
is required. Windows 10 1809+ or Windows 11 with a Bluetooth LE adapter.
EOF

# ---------------------------------------------------------------------------
# Zip
# ---------------------------------------------------------------------------
ZIP="$DIST/$PACKAGE-v$VERSION.zip"
rm -f "$ZIP"

if command -v zip >/dev/null 2>&1; then
    (cd "$DIST" && zip -qr "$(basename "$ZIP")" "$PACKAGE")
elif command -v python3 >/dev/null 2>&1; then
    (cd "$DIST" && python3 -m zipfile -c "$(basename "$ZIP")" "$PACKAGE")
elif command -v python >/dev/null 2>&1; then
    (cd "$DIST" && python -m zipfile -c "$(basename "$ZIP")" "$PACKAGE")
else
    echo "error: neither zip nor python is available to create the archive." >&2
    exit 1
fi

echo
echo "Staged: $STAGE"
ls -la "$STAGE"
echo
echo "Archive: $ZIP"
ls -la "$ZIP"
if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$ZIP"
fi
