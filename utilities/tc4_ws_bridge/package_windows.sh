#!/usr/bin/env bash
#
# Build the Windows bridge and stage everything needed on a Windows machine:
#   dist/tc4-ws-bridge-win64/
#     tc4-ws-bridge.exe
#     artisan/tc4_websocket.aset
#     README.md
#     QUICKSTART.txt
#   dist/tc4-ws-bridge-win64-v<version>.zip
#
# On Linux this uses cargo-xwin; on Windows (Git Bash/MSYS2) it uses cargo.
# The exe is built with +crt-static so it needs no VC++ redistributable.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

TARGET="x86_64-pc-windows-msvc"
VERSION="$(sed -n 's/^version = "\(.*\)"$/\1/p' Cargo.toml | head -n1)"
VERSION="${VERSION:-0.0.0}"
PACKAGE="tc4-ws-bridge-win64"
DIST="$SCRIPT_DIR/dist"
STAGE="$DIST/$PACKAGE"
EXE="$SCRIPT_DIR/target/$TARGET/release/tc4-ws-bridge.exe"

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

# ---------------------------------------------------------------------------
# Stage
# ---------------------------------------------------------------------------
rm -rf "$STAGE"
mkdir -p "$STAGE/artisan"
cp "$EXE" "$STAGE/tc4-ws-bridge.exe"
cp "$SCRIPT_DIR/artisan/tc4_websocket.aset" "$STAGE/artisan/"
cp "$SCRIPT_DIR/README.md" "$STAGE/README.md"

cat > "$STAGE/QUICKSTART.txt" <<'EOF'
CuLink TC4 -> Artisan Scope WebSocket bridge (Windows)
======================================================

1. Copy this folder to the Windows PC and keep the files together.

2. Run tc4-ws-bridge.exe (double-click, or from a terminal).
   It prints something like:
     TC4 WebSocket bridge listening on ws://127.0.0.1:8765/
   Leave it running during the roast.

3. In Artisan Scope: Config -> Device -> WebSocket (device id 111).
   WebSocket tab:
     Host                   127.0.0.1
     Port                   8765
     Path                   /        (the bridge accepts any path)
     Message ID node        id
     Command node           command
     Data node              data
     Request data command   getData
     Request timeout        0.5

4. Channel mapping (WebSocket tab / channel table):
     channel 1 (Bean/BT) = beanTemp   (mode C, or F if started with --units F)
     channel 2 (ET)      = ambientTemp (always -1.0: no ET probe)

   Optional: import artisan/tc4_websocket.aset via Machines -> Import.
   Verify the WebSocket fields after importing; the steps above are authoritative.

5. If no BLE device is found, pass the address:
     tc4-ws-bridge.exe --address F4:12:FA:11:22:33
   To test Artisan without hardware:
     tc4-ws-bridge.exe --dummy
   Full options: tc4-ws-bridge.exe --help   (see also README.md)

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
