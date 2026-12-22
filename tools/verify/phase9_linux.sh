#!/usr/bin/env bash
# Phase 9 Linux desktop target verification (run inside WSL/Linux, as root so
# the integration tests can open /dev/uinput and read /dev/input/event*):
#
#   wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux.sh
#
# Env overrides: CARGO_HOME, RUSTUP_HOME, CARGO_TARGET_DIR, WIFI_HID_VERIFY_LOG.
# Covers: 61 unit tests (59 lib + 2 CLI), tests/linux_tray.rs (private dbus-daemon + mock
# StatusNotifierWatcher + real target/client + SNI/dbusmenu assertions + QR SVG
# matrix check + menu events), tests/linux_uinput.rs (real evdev keyboard/mouse
# loopback), then a release build.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT/sender" || exit 1
RUNTIME="$ROOT/tools/verify/.runtime"
mkdir -p "$RUNTIME"
LOG="${WIFI_HID_VERIFY_LOG:-$RUNTIME/p9_linux_verify.log}"

# Rust toolchain discovery: honour the caller's environment, otherwise fall back
# to $HOME/.cargo and then to any other user's rustup install (needed when this
# script runs as root but rustup lives in a normal user's home).
CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}"
if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
    for d in /home/*/.cargo; do
        if [ -x "$d/bin/cargo" ]; then CARGO_HOME="$d"; break; fi
    done
fi
RUSTUP_HOME="${RUSTUP_HOME:-$(dirname "$CARGO_HOME")/.rustup}"
CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$HOME/wifihid-target}"
export CARGO_HOME RUSTUP_HOME CARGO_TARGET_DIR
export PATH="$CARGO_HOME/bin:$PATH"
if ! command -v cargo >/dev/null 2>&1; then
    echo "ERROR: cargo not found (set CARGO_HOME or install rustup)" | tee "$LOG"
    exit 1
fi

if [ "$(id -u)" != "0" ]; then
    echo "ERROR: run as root so tests can open /dev/uinput and /dev/input/event*" | tee "$LOG"
    echo "       (e.g. wsl -d Debian -u root -- bash $ROOT/tools/verify/phase9_linux.sh)" | tee -a "$LOG"
    exit 1
fi
if [ ! -e /dev/uinput ]; then
    echo "ERROR: /dev/uinput not present (load the uinput module first)" | tee "$LOG"
    exit 1
fi
if ! command -v dbus-daemon >/dev/null 2>&1; then
    echo "ERROR: dbus-daemon missing (apt-get install dbus)" | tee "$LOG"
    exit 1
fi

echo "== cargo test (61 unit tests = 59 lib + 2 CLI, plus linux_tray + linux_uinput) ==" | tee "$LOG"
cargo test -- --nocapture 2>&1 | tee -a "$LOG" >/dev/null
status=${PIPESTATUS[0]}
grep -E "^(running |test result|     Running|\[test\]|error|FAILED|warning: unused)" "$LOG"
if [ "$status" != "0" ]; then
    echo "FAIL cargo test exited with $status (full log: $LOG)"
    exit "$status"
fi

echo "== cargo build --release ==" | tee -a "$LOG"
cargo build --release 2>&1 | tee -a "$LOG" | tail -2
ls -l "$CARGO_TARGET_DIR/release/wifihid-sender" "$CARGO_TARGET_DIR/release/wifihid-target" | tee -a "$LOG"
echo "PASS linux target verification (log: $LOG)"
