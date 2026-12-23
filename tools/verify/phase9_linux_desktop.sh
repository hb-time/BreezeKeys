#!/usr/bin/env bash
# Phase 9 Linux desktop packaging verification (WSL/Linux; no root needed for
# the packaging part because /dev/uinput is skipped with --no-udev):
#
#   wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux_desktop.sh
#
# Covers: install.sh (binary/menu entry/icon/autostart/desktop shortcut),
# desktop-file-validate, --help/unknown-option, log redirection to
# $XDG_STATE_HOME/wifihid/wifihid-target.log, auto-generated pc_target.psk,
# single instance (second launch exits 0 + first instance opens the QR SVG),
# SIGTERM/SIGINT graceful shutdown, PSK reuse, uninstall.sh (keeps PSK) and
# uninstall.sh --purge.
#
# Env overrides: CARGO_TARGET_DIR, WIFI_HID_TARGET_BIN, WIFI_HID_VERIFY_LOG.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
RUNTIME="$ROOT/tools/verify/.runtime"
mkdir -p "$RUNTIME"
LOG="${WIFI_HID_VERIFY_LOG:-$RUNTIME/p9_linux_desktop.log}"
: > "$LOG"

PASS=0
FAIL=0
say() {
    printf '%s\n' "$*" | tee -a "$LOG"
}
ok() {
    PASS=$((PASS + 1))
    printf 'PASS %s\n' "$*" | tee -a "$LOG"
}
bad() {
    FAIL=$((FAIL + 1))
    printf 'FAIL %s\n' "$*" | tee -a "$LOG"
}

say "== syntax =="
for script in install.sh uninstall.sh; do
    if bash -n "$ROOT/packaging/linux/$script"; then ok "bash -n $script"; else bad "bash -n $script"; fi
done

BIN="${WIFI_HID_TARGET_BIN:-${CARGO_TARGET_DIR:-$HOME/wifihid-target}/release/wifihid-target}"
if [ ! -x "$BIN" ]; then
    say "== release binary missing, building =="
    (
        cd "$ROOT/sender" || exit 1
        CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}"
        if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
            for d in /home/*/.cargo; do
                if [ -x "$d/bin/cargo" ]; then CARGO_HOME="$d"; break; fi
            done
        fi
        RUSTUP_HOME="${RUSTUP_HOME:-$(dirname "$CARGO_HOME")/.rustup}"
        CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$HOME/wifihid-target}"
        PATH="$CARGO_HOME/bin:/usr/local/bin:/usr/bin:/bin" \
            CARGO_HOME="$CARGO_HOME" \
            RUSTUP_HOME="$RUSTUP_HOME" \
            CARGO_TARGET_DIR="$CARGO_TARGET_DIR" \
            cargo build --release
    ) 2>&1 | tee -a "$LOG"
    BIN="${CARGO_TARGET_DIR:-$HOME/wifihid-target}/release/wifihid-target"
fi
[ -x "$BIN" ] || { say "FAIL cannot build wifihid-target"; exit 1; }
say "== binary: $BIN ($(stat -c %s "$BIN") B) =="

if ! command -v dbus-daemon >/dev/null 2>&1; then
    say "FAIL dbus-daemon missing (apt-get install dbus)"
    exit 1
fi

WORK="$RUNTIME/p9_linux_desktop"
HOMEDIR="$WORK/home"
rm -rf "$WORK"
mkdir -p "$HOMEDIR/Desktop" "$HOMEDIR/.local/state/wifihid/wifihid-runtime"
chmod 700 "$HOMEDIR/.local/state/wifihid/wifihid-runtime"
STATE_DIR="$HOMEDIR/.local/state/wifihid"
TARGET_LOG="$STATE_DIR/wifihid-target.log"
PSK_FILE="$STATE_DIR/pc_target.psk"
BUSFILE="$WORK/dbus.addr"
BIN_DST="$HOMEDIR/.local/bin/wifihid-target"
APP_FILE="$HOMEDIR/.local/share/applications/wifihid-target.desktop"
ICON="$HOMEDIR/.local/share/icons/hicolor/512x512/apps/wifihid-target.png"
AUTOSTART_FILE="$HOMEDIR/.config/autostart/wifihid-target.desktop"
SHORTCUT_FILE="$HOMEDIR/Desktop/wifihid-target.desktop"
export HOME="$HOMEDIR"
export XDG_CONFIG_HOME="$HOMEDIR/.config"
export XDG_STATE_HOME="$HOMEDIR/.local/state"
export XDG_RUNTIME_DIR="$STATE_DIR/wifihid-runtime"

PID1=""
BUS_PID=""
cleanup() {
    [ -n "$PID1" ] && kill -9 "$PID1" 2>/dev/null
    [ -n "$BUS_PID" ] && kill -9 "$BUS_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

wait_log() {
    local file="$1" pattern="$2" secs="${3:-8}" i=0
    while [ "$i" -lt $((secs * 10)) ]; do
        grep -Fq -- "$pattern" "$file" 2>/dev/null && return 0
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

# Reaps a child pid; a terminated child stays a zombie (kill -0 keeps
# succeeding) until `wait`, so poll the process state instead.
wait_child() {
    local pid="$1" secs="${2:-10}" i=0 stat
    while [ "$i" -lt $((secs * 10)) ]; do
        stat="$(ps -o stat= -p "$pid" 2>/dev/null | tr -d '[:space:]')"
        case "$stat" in
            "") return 0 ;;
            Z*) return 0 ;;
        esac
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

# 1. install ---------------------------------------------------------------
say "== install.sh =="
bash "$ROOT/packaging/linux/install.sh" --binary "$BIN" --no-udev --autostart --shortcut 2>&1 | tee -a "$LOG"
rc=${PIPESTATUS[0]}
if [ "$rc" = 0 ]; then ok "install.sh exited 0"; else bad "install.sh exited $rc"; fi

# 2. installed files -------------------------------------------------------
if [ -x "$BIN_DST" ]; then ok "binary installed+executable (.local/bin/wifihid-target)"; else bad "binary missing"; fi
if cmp -s "$BIN" "$BIN_DST"; then ok "installed binary is byte-identical to release build"; else bad "binary differs"; fi
if [ -f "$APP_FILE" ]; then ok "application entry installed"; else bad "application entry missing"; fi
if grep -Fxq "Exec=\"$BIN_DST\"" "$APP_FILE"; then ok "Exec is the absolute installed path"; else bad "Exec line unexpected: $(grep -F 'Exec=' "$APP_FILE")"; fi
if grep -Fxq "TryExec=$BIN_DST" "$APP_FILE"; then ok "TryExec is the absolute installed path"; else bad "TryExec missing/wrong"; fi
if grep -Fxq "Type=Application" "$APP_FILE" && grep -Fxq "Icon=wifihid-target" "$APP_FILE" \
    && grep -Fxq "Name=BreezeKeys 目标端" "$APP_FILE" && grep -Fxq "Terminal=false" "$APP_FILE" \
    && grep -Fxq "Categories=Utility;" "$APP_FILE"; then
    ok "Type/Icon/Name/Terminal/Categories keys present"
else
    bad "desktop entry keys incomplete"
fi
if [ -f "$ICON" ] && [ "$(head -c 8 "$ICON" | od -An -tx1 | tr -d ' \n')" = "89504e470d0a1a0a" ]; then ok "PNG icon installed"; else bad "icon missing/invalid"; fi
if [ -f "$AUTOSTART_FILE" ] && cmp -s "$APP_FILE" "$AUTOSTART_FILE"; then
    ok "--autostart entry installed (same content as menu entry)"
else
    bad "--autostart entry missing"
fi
if [ -x "$SHORTCUT_FILE" ] && cmp -s "$APP_FILE" "$SHORTCUT_FILE"; then
    ok "--shortcut desktop launcher installed (trusted/executable)"
else
    bad "desktop shortcut missing"
fi
if command -v desktop-file-validate >/dev/null 2>&1; then
    if desktop-file-validate "$APP_FILE" >>"$LOG" 2>&1; then
        ok "desktop-file-validate: no errors"
    else
        bad "desktop-file-validate reported errors"
    fi
    if desktop-file-validate "$AUTOSTART_FILE" >>"$LOG" 2>&1; then
        ok "desktop-file-validate: autostart entry valid"
    else
        bad "desktop-file-validate: autostart entry invalid"
    fi
else
    say "NOTE desktop-file-validate not installed; key checks above used instead"
fi

# 3. CLI contract ----------------------------------------------------------
say "== CLI =="
out="$(HOME="$HOMEDIR" "$BIN_DST" --help 2>&1)"
rc=$?
if [ "$rc" = 0 ] && printf '%s' "$out" | grep -Fq 'Usage:'; then
    ok "--help prints usage and exits 0"
else
    bad "--help failed (exit $rc)"
fi
HOME="$HOMEDIR" "$BIN_DST" --bogus >/dev/null 2>&1
rc=$?
if [ "$rc" = 1 ]; then ok "--bogus exits 1 (fatal path)"; else bad "--bogus exit code $rc (expected 1)"; fi

# 4. first launch: log redirection, PSK, listening -------------------------
say "== first launch =="
dbus-daemon --session --print-address=1 --nofork >"$BUSFILE" 2>/dev/null &
BUS_PID=$!
i=0
while [ ! -s "$BUSFILE" ] && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
ADDR="$(head -1 "$BUSFILE")"
if printf '%s' "$ADDR" | grep -Fq 'unix:'; then ok "private dbus-daemon up"; else bad "dbus-daemon address missing"; fi

DBUS_SESSION_BUS_ADDRESS="$ADDR" "$BIN_DST" --port 37651 --name P9-Linux-Target >/dev/null 2>&1 &
PID1=$!
if wait_log "$TARGET_LOG" "[pc] wifihid PC target listening on 0.0.0.0:37651" 10; then
    ok "log redirected to \$XDG_STATE_HOME/wifihid/wifihid-target.log and listening"
else
    bad "target log/listening not reached"
fi
if grep -Fq '[tray] StatusNotifierItem registered' "$TARGET_LOG"; then
    ok "tray item registered with the session-bus watcher"
elif grep -Fq 'StatusNotifierWatcher unavailable' "$TARGET_LOG"; then
    ok "tray item exported (private bus has no watcher -> documented WARN path)"
else
    bad "tray startup log missing"
fi
if [ -f "$PSK_FILE" ] && grep -Eqx '[0-9a-f]{64}' "$PSK_FILE"; then
    ok "auto-generated pc_target.psk (64 hex)"
else
    bad "pc_target.psk missing/invalid"
fi
PSK="$(tr -d '[:space:]' <"$PSK_FILE")"
URI="$(grep -F '[pc] target URI: ' "$TARGET_LOG" | tail -1 | sed 's/.*target URI: //')"
if printf '%s' "$URI" | grep -Fq "psk=$PSK"; then ok "pairing URI embeds the persisted PSK"; else bad "URI/PSK mismatch: $URI"; fi
if printf '%s' "$URI" | grep -Fq 'bus=virtual&enc=1'; then ok "pairing URI declares bus=virtual&enc=1"; else bad "URI flags missing"; fi

# 5. single instance -------------------------------------------------------
say "== single instance =="
out="$(DBUS_SESSION_BUS_ADDRESS="$ADDR" timeout 10 "$BIN_DST" --port 37651 2>&1)"
rc=$?
if [ "$rc" = 0 ]; then ok "second launch exited 0 (no second server)"; else bad "second launch exit code $rc"; fi
if printf '%s' "$out" | grep -Fq 'another instance is already running'; then
    ok "second launch reported the running instance"
else
    bad "second launch message missing"
fi
if wait_log "$TARGET_LOG" "[target] activation request from another launch" 6 \
    && wait_log "$TARGET_LOG" "[tray] pairing URI: $URI" 6; then
    ok "first instance opened the pairing QR on request"
else
    bad "first instance did not handle the activation request"
fi
SVG="$(printf '%s/wifihid-pairing-qr-%d.svg' "$XDG_RUNTIME_DIR" "$PID1")"
if [ -f "$SVG" ] && head -c 200 "$SVG" | grep -Fq '<svg'; then
    ok "pairing QR SVG written for the running instance ($(stat -c %s "$SVG") B)"
else
    bad "pairing QR SVG missing"
fi
if [ "$(grep -c -- '--- wifihid-target start' "$TARGET_LOG")" = 1 ]; then
    ok "no second start marker in the log (single instance)"
else
    bad "log has $(grep -c -- '--- wifihid-target start' "$TARGET_LOG") start markers"
fi
if [ "$(pgrep -c -x wifihid-target)" = 1 ]; then ok "exactly one wifihid-target process"; else bad "process count $(pgrep -c -x wifihid-target)"; fi
if command -v ss >/dev/null 2>&1; then
    n="$(ss -H -ltn 'sport = :37651' 2>/dev/null | wc -l)"
    if [ "$n" = 1 ]; then ok "exactly one TCP listener on :37651"; else bad "listener count $n"; fi
else
    say "NOTE ss not installed; listener count check skipped"
fi

# 6. graceful shutdown (SIGTERM) ------------------------------------------
say "== SIGTERM =="
kill -TERM "$PID1"
if wait_child "$PID1" 10; then ok "SIGTERM: process ended within 10s"; else bad "SIGTERM: process did not end"; fi
wait "$PID1"
rc=$?
if [ "$rc" = 0 ]; then ok "SIGTERM exit code 0"; else bad "SIGTERM exit code $rc"; fi
if grep -Fq '[target] SIGTERM received; shutting down' "$TARGET_LOG" \
    && grep -Fq '[pc] shutdown requested; stopping target' "$TARGET_LOG"; then
    ok "graceful shutdown logged (signal -> receiver stop)"
else
    bad "graceful shutdown log missing"
fi
PID1=""

# 7. PSK reuse + SIGINT ----------------------------------------------------
say "== restart (PSK reuse) + SIGINT =="
before="$(wc -l <"$TARGET_LOG")"
DBUS_SESSION_BUS_ADDRESS="$ADDR" "$BIN_DST" --port 37651 --name P9-Linux-Target >/dev/null 2>&1 &
PID1=$!
if wait_log "$TARGET_LOG" "[target] reusing saved PSK" 10; then
    ok "restart reuses the saved PSK"
else
    bad "PSK reuse log missing"
fi
URI2="$(grep -F '[pc] target URI: ' "$TARGET_LOG" | tail -1 | sed 's/.*target URI: //')"
if [ "$URI2" = "$URI" ]; then ok "restart advertises the same pairing URI"; else bad "URI changed: $URI2"; fi
kill -INT "$PID1"
if wait_child "$PID1" 10; then ok "SIGINT: process ended within 10s"; else bad "SIGINT: process did not end"; fi
wait "$PID1"
rc=$?
if [ "$rc" = 0 ] && grep -Fq '[target] SIGINT received; shutting down' "$TARGET_LOG"; then
    ok "SIGINT exit code 0 + log line"
else
    bad "SIGINT exit code $rc / log line missing"
fi
PID1=""
if [ "$(wc -l <"$TARGET_LOG")" -gt "$before" ]; then ok "second run appended to the same log file"; else bad "log not appended"; fi

# 8. installed tree (evidence) --------------------------------------------
say "== installed tree =="
(cd "$HOMEDIR" && find . -path ./.local/state/wifihid/wifihid-runtime -prune -o -print | sort) | tee -a "$LOG"

# 9. uninstall (keep PSK) --------------------------------------------------
say "== uninstall.sh (keep state) =="
bash "$ROOT/packaging/linux/uninstall.sh" --keep-udev 2>&1 | tee -a "$LOG"
rc=${PIPESTATUS[0]}
if [ "$rc" = 0 ]; then ok "uninstall.sh exited 0"; else bad "uninstall.sh exited $rc"; fi
for f in "$BIN_DST" "$APP_FILE" "$AUTOSTART_FILE" "$SHORTCUT_FILE" "$ICON"; do
    if [ ! -e "$f" ]; then ok "removed: ${f#"$HOMEDIR"/}"; else bad "still present: ${f#"$HOMEDIR"/}"; fi
done
if [ -f "$PSK_FILE" ]; then ok "state dir kept (PSK + log survive uninstall)"; else bad "PSK deleted by default uninstall"; fi

# 10. reinstall + uninstall --purge ---------------------------------------
say "== reinstall + uninstall.sh --purge =="
bash "$ROOT/packaging/linux/install.sh" --binary "$BIN" --no-udev >/dev/null 2>&1
rc=$?
if [ "$rc" = 0 ]; then ok "reinstall for --purge test"; else bad "reinstall failed"; fi
bash "$ROOT/packaging/linux/uninstall.sh" --keep-udev --purge 2>&1 | tee -a "$LOG"
rc=${PIPESTATUS[0]}
if [ "$rc" = 0 ]; then ok "uninstall --purge exited 0"; else bad "uninstall --purge exited $rc"; fi
if [ ! -d "$STATE_DIR" ]; then ok "state dir (PSK + logs) removed by --purge"; else bad "state dir not purged"; fi
if [ ! -e "$BIN_DST" ]; then ok "binary removed after --purge run"; else bad "binary still present"; fi

# 11. no leftovers ---------------------------------------------------------
kill -9 "$BUS_PID" 2>/dev/null
wait "$BUS_PID" 2>/dev/null
BUS_PID=""
if ! pgrep -x wifihid-target >/dev/null 2>&1; then ok "no wifihid-target process left"; else bad "leftover target process"; fi

say ""
if [ "$FAIL" = 0 ]; then
    say "PASS linux desktop packaging verification ($PASS PASS / 0 FAIL)"
    exit 0
fi
say "FAIL linux desktop packaging verification ($PASS PASS / $FAIL FAIL)"
exit 1
