#!/usr/bin/env bash
#
# Dio — build and flash Ph3b3-Chan onto an M5Stack CoreS3.
#
#   ./flash.sh                 build Dio and write her
#   ./flash.sh --device pan    build a second unit with its own identity
#   ./flash.sh --build-only    build and verify, write nothing
#
# One-time toolchain setup happens automatically. Everything is NVS-safe: the
# app is written at 0x10000, so saved WiFi and server settings survive a flash.
#
# WHY THIS SCRIPT EXISTS. Identity is compiled in — SC_DEVICE_NAME is what the
# server keys device auth, captures and memory off — so a binary built for one
# unit, written to another, makes two robots fight over one identity. Three
# things here stop that, and each has been tripped in real use:
#
#   1. arduino-cli overwrites Ph3b3-Chan/build/ whatever --output-dir says, so
#      that directory is NEVER flashed from. Each device builds to and is
#      written from its own build-<device>/.
#   2. The MAC is read off the board and checked against units.conf BEFORE the
#      build. Dio and Pan are both CoreS3 on the same FQBN and both appear as
#      /dev/ttyACM*, so the board type cannot tell them apart. Neither can you.
#   3. The compiled binary's own identity string is read back and confirmed
#      before a single byte is written.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SKETCH="$REPO/Ph3b3-Chan"
FQBN="m5stack:esp32:m5stack_cores3"
BIN="$HOME/.local/bin"
ARDUINO_CLI="$(command -v arduino-cli || echo "$BIN/arduino-cli")"
ESPTOOL="$(command -v esptool || echo "$BIN/esptool")"

DEVICE="dio"
PORT=""
BUILD_ONLY=0
ASSUME_YES=0
BAUD=921600

if [ -t 1 ]; then
    B=$'\033[1m'; DIM=$'\033[2m'; GRN=$'\033[32m'; YEL=$'\033[33m'; RED=$'\033[31m'; N=$'\033[0m'
else
    B=""; DIM=""; GRN=""; YEL=""; RED=""; N=""
fi
step() { echo; echo "${B}==> $*${N}"; }
ok()   { echo "  ${GRN}✓${N} $*"; }
note() { echo "  ${DIM}$*${N}"; }
warn() { echo "  ${YEL}!${N} $*"; }
die()  { echo; echo "${RED}✗ $*${N}" >&2; exit 1; }
confirm() {
    local q="$1" reply
    [ "$ASSUME_YES" = 1 ] && return 0
    [ -e /dev/tty ] || die "Not a terminal, and this needs confirming. Re-run with --yes if you are certain."
    read -r -p "  $q [y/N] " reply < /dev/tty || return 1
    [[ "$reply" =~ ^[Yy] ]]
}

# ── Board plumbing ────────────────────────────────────────────────────────────
# The ESP32-S3's USB is provided by the chip itself, so any reset re-enumerates
# it and the old /dev/ttyACM* node goes stale — a port that worked a minute ago
# can be a dead file handle now. Both of these are therefore called again right
# before the write rather than trusted from earlier in the run.

resolve_port() {  # echoes a port, or dies
    if [ -n "$PORT" ] && [ -e "$PORT" ]; then echo "$PORT"; return; fi
    local found
    mapfile -t found < <(ls /dev/ttyACM* 2>/dev/null || true)
    case "${#found[@]}" in
        0) die "No /dev/ttyACM* found. Plug her in, or pass --port." ;;
        1) echo "${found[0]}" ;;
        *) die "More than one serial device present: ${found[*]}
   Iris is an ESP32-S3 too and looks identical here. Pass --port explicitly." ;;
    esac
}

# --after no-reset matters: without it, reading the MAC leaves her in the ROM
# bootloader, and she reboots out of it partway through a 90-second build. The
# port then re-enumerates and the write fails on a node that no longer exists.
# That is not hypothetical — it is exactly how this failed the first time.
read_board_mac() {  # read_board_mac <port>
    "$ESPTOOL" --port "$1" --no-stub --after no-reset read-mac 2>/dev/null \
        | grep -oiE '([0-9a-f]{2}:){5}[0-9a-f]{2}' | head -1 | tr 'A-Z' 'a-z'
}

usage() {
    cat <<'EOF'
Build and flash Ph3b3-Chan.

  flash.sh [options]

Options:
  --device <id>   Which unit to build for (default: dio). Must match a row in
                  units.conf, or you'll be asked to confirm the MAC by hand.
  --port <dev>    Serial port (default: the single /dev/ttyACM* present)
  --build-only    Build and verify, write nothing
  --baud <n>      Flash baud rate (default: 921600)
  --yes           Skip confirmations — only when you are certain of the unit
  --help          This text

First run:
  cp Ph3b3-Chan/secrets.example.h Ph3b3-Chan/secrets.h   # then fill it in
  cp units.example.conf units.conf                        # then add your MACs
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --device)     DEVICE="${2:?--device needs an id}"; shift 2 ;;
        --port)       PORT="${2:?--port needs a device}"; shift 2 ;;
        --baud)       BAUD="${2:?--baud needs a number}"; shift 2 ;;
        --build-only) BUILD_ONLY=1; shift ;;
        --yes|-y)     ASSUME_YES=1; shift ;;
        --help|-h)    usage; exit 0 ;;
        *)            die "Unknown option: $1  (try --help)" ;;
    esac
done

echo
echo "${B}Ph3b3-Chan${N} → ${B}$DEVICE${N}"

# ── 1. Toolchain ──────────────────────────────────────────────────────────────
# NEVER PlatformIO. `pio run` builds a ~1.0 MB binary from an orphaned prototype
# and bricks the device. arduino-cli only — that is why this installs it rather
# than accepting whatever is on PATH.
step "Toolchain"

if [ ! -x "$ARDUINO_CLI" ]; then
    note "Installing arduino-cli → $BIN"
    mkdir -p "$BIN"
    curl -fsSL https://raw.githubusercontent.com/arduino/arduino-cli/master/install.sh | BINDIR="$BIN" sh
    ARDUINO_CLI="$BIN/arduino-cli"
fi
ok "arduino-cli: $ARDUINO_CLI"

[ -f "$HOME/.arduino15/arduino-cli.yaml" ] || "$ARDUINO_CLI" config init >/dev/null
M5_URL="https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json"
if ! "$ARDUINO_CLI" config dump 2>/dev/null | grep -q "$M5_URL"; then
    note "Adding the M5Stack board index"
    "$ARDUINO_CLI" config add board_manager.additional_urls "$M5_URL"
    "$ARDUINO_CLI" core update-index >/dev/null
fi

if "$ARDUINO_CLI" core list 2>/dev/null | grep -q "^m5stack:esp32"; then
    ok "m5stack:esp32 core present"
else
    note "Installing m5stack:esp32 core (a few minutes)"
    "$ARDUINO_CLI" core update-index >/dev/null
    "$ARDUINO_CLI" core install m5stack:esp32
    ok "core installed"
fi

for lib in M5Unified ArduinoJson StackChan-BSP; do
    if "$ARDUINO_CLI" lib list 2>/dev/null | grep -q "^$lib "; then
        ok "$lib"
    else
        note "Installing $lib"
        "$ARDUINO_CLI" lib install "$lib" >/dev/null
        ok "$lib installed"
    fi
done

if [ ! -x "$ESPTOOL" ]; then
    note "Installing esptool"
    if command -v pipx >/dev/null 2>&1; then pipx install esptool >/dev/null
    else pip install --user --quiet esptool; fi
    ESPTOOL="$(command -v esptool || echo "$BIN/esptool")"
fi
[ -x "$ESPTOOL" ] || die "esptool not found. Install it, then re-run:  pipx install esptool"
ok "esptool: $ESPTOOL"

# ── 2. Credentials ────────────────────────────────────────────────────────────
# A first-boot seed only — the live values move to NVS and are edited from her
# setup portal, so changing servers later never means reflashing.
step "Credentials"

if [ ! -f "$SKETCH/secrets.h" ]; then
    cp "$SKETCH/secrets.example.h" "$SKETCH/secrets.h"
    echo
    die "Created Ph3b3-Chan/secrets.h from the example.
   Fill in your Ph3b3 host, port, user and password, then run this again.
   (It is gitignored — it never gets committed.)"
fi
if grep -q '192\.168\.x\.x\|your-user\|your-pass' "$SKETCH/secrets.h"; then
    warn "secrets.h still has placeholder values from the example."
    note "She will boot and open her setup portal, but won't reach a server until you fix it."
    confirm "Flash anyway?" || exit 1
else
    ok "secrets.h looks filled in"
fi

# ── 3. Which unit is this ─────────────────────────────────────────────────────
# units.conf is gitignored: a MAC identifies a device you own and does not
# belong in a public repo. Format, whitespace-separated:
#     <device-id>  <MAC>  <Label>  <argus-fw-hash>
step "Identity"

DEV_NAME=""; DEV_LABEL=""; DEV_HASH=""; DEV_MAC=""
if [ -f "$REPO/units.conf" ]; then
    while read -r id mac label hash _rest; do
        case "$id" in ''|'#'*) continue ;; esac
        if [ "$id" = "$DEVICE" ]; then
            DEV_MAC="$mac"; DEV_LABEL="$label"; DEV_HASH="$hash"
        fi
    done < "$REPO/units.conf"
fi

# Dio IS the default build — the firmware's own #ifndef defaults are hers, and
# nothing else may claim them. A second unit must be named in units.conf.
if [ -z "$DEV_LABEL" ]; then
    if [ "$DEVICE" = "dio" ]; then
        DEV_NAME="stackchan"; DEV_LABEL="Dio"; DEV_HASH="dio-pwrhold1"
        warn "No units.conf entry for 'dio' — using the firmware defaults."
        note "Add one (see units.example.conf) and the MAC check below becomes automatic."
    else
        die "No units.conf entry for '$DEVICE'.
   A second unit needs its own identity, or it will fight the first one over
   device auth, captures and memory. Copy units.example.conf → units.conf and
   add a row for it."
    fi
else
    DEV_NAME="$DEVICE"
    [ "$DEVICE" = "dio" ] && DEV_NAME="stackchan"   # Dio's wire name predates the ids
fi
ok "wire name: $DEV_NAME   label: $DEV_LABEL   fw hash: $DEV_HASH"

# ── 4. The board in front of you ──────────────────────────────────────────────
# Before the build, not after: if the wrong unit is plugged in, you should find
# out in two seconds rather than at the end of a compile. Skipped entirely for
# --build-only, which needs no board because it writes nothing.
READ_MAC=""
if [ "$BUILD_ONLY" = 1 ]; then
    step "Board"
    note "Skipped — --build-only writes nothing."
else
step "Board"

PORT="$(resolve_port)"
ok "port: $PORT"

READ_MAC="$(read_board_mac "$PORT")"
[ -n "$READ_MAC" ] || die "Couldn't read a MAC from $PORT.
   Check the cable (a charge-only cable enumerates nothing) and that she is on."

if [ -n "$DEV_MAC" ]; then
    if [ "$READ_MAC" = "$(echo "$DEV_MAC" | tr 'A-Z' 'a-z')" ]; then
        ok "MAC $READ_MAC matches '$DEVICE'"
    else
        # This is the guard the whole script exists for.
        OTHER="$(awk -v m="$READ_MAC" 'tolower($2)==m && $1!~/^#/ {print $1}' "$REPO/units.conf" 2>/dev/null | head -1)"
        die "WRONG UNIT.
   Plugged in : $READ_MAC${OTHER:+  (that is '$OTHER')}
   Asked for  : $DEV_MAC  ('$DEVICE')
   Flashing this would put ${DEV_LABEL}'s identity on the other robot.
   ${OTHER:+Run:  ./flash.sh --device $OTHER}"
    fi
else
    warn "No MAC on record for '$DEVICE'."
    echo "  This board reads: ${B}$READ_MAC${N}"
    echo "  About to compile in: ${B}$DEV_LABEL${N} (wire name '$DEV_NAME')"
    confirm "Is that the right robot?" || die "Stopped. Add the MAC to units.conf and re-run."
fi
fi

# ── 5. Build ──────────────────────────────────────────────────────────────────
# Own output dir per device. Ph3b3-Chan/build/ gets clobbered by arduino-cli no
# matter what is passed here, which is exactly why nothing flashes from it.
step "Building"

OUT="$SKETCH/build-$DEVICE"
EXTRA="-DSC_DEVICE_NAME=\"$DEV_NAME\" -DSC_DEVICE_LABEL=\"$DEV_LABEL\" -DARGUS_FW_HASH=\"$DEV_HASH\""
note "→ $OUT"
"$ARDUINO_CLI" compile --fqbn "$FQBN" \
    --build-property "compiler.cpp.extra_flags=$EXTRA" \
    --output-dir "$OUT" "$SKETCH"

APP="$OUT/Ph3b3-Chan.ino.bin"
[ -f "$APP" ] || die "Build produced no binary at $APP"

# arduino-cli writes Ph3b3-Chan/build/ as well, ignoring --output-dir, so that
# tree now holds THIS device's binary under a neutral name that older docs point
# flashing at. Verified: a --device pan build leaves a Pan image sitting in
# build/ where a hand-typed flash would pick it up and put Pan's identity on
# Dio. It is a regenerable artifact, so the fix is to not leave it lying there.
if [ -d "$SKETCH/build" ]; then
    rm -rf "$SKETCH/build"
    note "Removed the stale Ph3b3-Chan/build/ tree (it held this build under a neutral name)"
fi

# ── 6. Verify before writing ──────────────────────────────────────────────────
step "Verifying the binary"

SIZE="$(stat -c%s "$APP")"
printf "  size: %s bytes (%.2f MB)\n" "$SIZE" "$(echo "$SIZE" | awk '{print $1/1048576}')"
if [ "$SIZE" -lt 1200000 ]; then
    die "That is the ~1.0 MB wrong-target signature — a correct build is ~1.5 MB.
   Something built the orphaned prototype. Do not write this to the device."
fi
ok "size is in range"

# SC_DEVICE_LABEL "-Setup" is concatenated at compile time, so the label is a
# literal in the image. Read it back rather than trusting the flags went in.
FOUND="$(strings "$APP" | grep -E '^[A-Za-z0-9_]+-Setup$' | sort -u | head -3 | tr '\n' ' ')"
if echo "$FOUND" | grep -qw "$DEV_LABEL-Setup"; then
    ok "identity in the image: $DEV_LABEL-Setup"
else
    die "IDENTITY MISMATCH — the built image does not carry '$DEV_LABEL-Setup'.
   Found instead: ${FOUND:-nothing}
   Writing this would give the wrong robot the wrong name. Stopping."
fi

if [ "$BUILD_ONLY" = 1 ]; then
    echo; ok "Built and verified. Nothing written (--build-only)."
    echo "  ${DIM}$APP${N}"; echo; exit 0
fi

# ── 7. Flash ──────────────────────────────────────────────────────────────────
# App at 0x10000 and boot_app0 at 0xe000 only. NVS lives at 0x9000 and is never
# touched, so her saved WiFi and server settings survive.
step "Flashing $DEV_LABEL"

BOOT_APP0="$(ls -1 "$HOME"/.arduino15/packages/m5stack/hardware/esp32/*/tools/partitions/boot_app0.bin 2>/dev/null | tail -1 || true)"
[ -f "$BOOT_APP0" ] || die "boot_app0.bin not found under ~/.arduino15 — is the m5stack:esp32 core installed?"

# Re-acquire the board. The check in step 4 was before a compile, and she can
# re-enumerate onto a new device node in that time — or be a different board
# entirely by now. Two seconds here against writing an identity to the wrong
# robot, or onto a stale handle.
PORT="$(resolve_port)"
NOW_MAC="$(read_board_mac "$PORT")"
[ -n "$NOW_MAC" ] || die "Lost contact with the board on $PORT before writing.
   She may have rebooted out of the bootloader. Unplug, plug back in, re-run."
if [ "$NOW_MAC" != "$READ_MAC" ]; then
    die "THE BOARD CHANGED between the check and the write.
   Then : $READ_MAC
   Now  : $NOW_MAC
   Nothing written."
fi
ok "re-confirmed $NOW_MAC on $PORT"

echo "  ${B}$DEV_LABEL${N} ($READ_MAC) on $PORT"
confirm "Write it?" || { echo "  Stopped. Nothing written."; exit 1; }

"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud "$BAUD" write-flash \
    0xe000  "$BOOT_APP0" \
    0x10000 "$APP"

echo
ok "${B}$DEV_LABEL is flashed.${N}"
cat <<EOF

  She homes her servos, then looks for a saved network.

  ${DIM}Servos jumping to their limit on USB is POWER, not code — the tilt axis
  cannot lift the head against gravity on a current-limited port. Give her a
  battery or a real supply before deciding anything is wrong.${N}

  No network saved? Her screen shows the portal:

      join WiFi  ${B}$DEV_LABEL-Setup${N}   then open  ${B}192.168.4.1${N}

  On this firmware, Settings → WiFi is the more reliable path — three slots,
  entered on her own screen. The phone portal has been seen to accept
  credentials and silently fail to persist them.

EOF
