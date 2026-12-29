#!/usr/bin/env bash
# Phase 9 Linux desktop packaging verification (WSL/Linux; no root needed for
# the packaging part because /dev/uinput is skipped with --no-udev, and the
# target itself runs with --no-inject when the caller is not root):
#
#   wsl -d Debian -u root -- bash /mnt/d/Project/CodingMe/breezekeys/tools/verify/phase9_linux_desktop.sh
#
# Covers: install.sh (binary/menu entry/icon/autostart/desktop shortcut),
# desktop-file-validate, --help/unknown-option, log redirection to
# $XDG_STATE_HOME/wifihid/wifihid-target.log, auto-generated pc_target.psk,
# single instance (second launch exits 0 + first instance opens the QR SVG),
# SIGTERM/SIGINT graceful shutdown, PSK reuse, uninstall.sh (keeps PSK),
# uninstall.sh --purge, and the .deb from packaging/linux/build-deb.sh
# (control/conffiles/payload/launcher, non-root postinst).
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
for script in install.sh uninstall.sh build-deb.sh; do
    if bash -n "$ROOT/packaging/linux/$script"; then ok "bash -n $script"; else bad "bash -n $script"; fi
done
for script in deb/postinst deb/postrm; do
    if sh -n "$ROOT/packaging/linux/$script"; then ok "sh -n $script"; else bad "sh -n $script"; fi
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

# The target now refuses to start when it cannot create its /dev/uinput device
# (that used to look like "connection closed during handshake" on the
# controller). Non-root runs therefore use --no-inject: the protocol, tray,
# single-instance and shutdown paths are still exercised, nothing is injected.
INJECT_FLAG=""
# Isolated single-instance namespace: a tray instance the developer is running
# must not intercept this test target (and vice versa).
INSTANCE_FLAG="--instance verify-$$"
if [ ! -w /dev/uinput ]; then
    INJECT_FLAG="--no-inject"
    say "NOTE /dev/uinput not writable for $(id -un): running the target with --no-inject"
else
    say "NOTE /dev/uinput writable: real uinput injection enabled"
fi

if ! command -v dbus-daemon >/dev/null 2>&1; then
    say "FAIL dbus-daemon missing (apt-get install dbus)"
    exit 1
fi

WORK="$(mktemp -d "$RUNTIME/p9_linux_desktop.XXXXXX")"
HOMEDIR="$WORK/home"
RUNTIMEDIR="$WORK/runtime"
mkdir -p "$HOMEDIR/Desktop" "$RUNTIMEDIR"
chmod 700 "$RUNTIMEDIR"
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
export XDG_RUNTIME_DIR="$RUNTIMEDIR"

PID1=""
BUS_PID=""
DEG_PID=""
cleanup() {
    [ -n "$PID1" ] && kill -9 "$PID1" 2>/dev/null
    [ -n "$DEG_PID" ] && kill -9 "$DEG_PID" 2>/dev/null
    [ -n "$BUS_PID" ] && kill -9 "$BUS_PID" 2>/dev/null
    # FUSE mounts left by gvfs/desktop portals under XDG_RUNTIME_DIR can make
    # removal fail in a live desktop session; the run itself is unaffected.
    rm -rf "$WORK" 2>/dev/null || true
}
trap cleanup EXIT

# Counts only this run's target processes: the developer's tray instance (and
# any other user instance) must never be mistaken for a test leftover.
test_target_pids() {
    local n=0 pid
    for pid in $(pgrep -x wifihid-target 2>/dev/null); do
        if tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null | grep -Fq -- "$INSTANCE_FLAG"; then
            n=$((n + 1))
        fi
    done
    printf '%s' "$n"
}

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
if [ -f "$ICON" ] && [ "$(head -c 8 "$ICON" | od -An -tx1 | tr -d ' \n')" = "89504e470d0a1a0a" ]; then ok "PNG launcher icon installed"; else bad "icon missing/invalid"; fi
# Tray theme icons generated by `wifihid-target --dump-icons` (brand artwork +
# waiting/connected badge) so StatusNotifierItem IconName resolves.
ICON_ROOT="$HOMEDIR/.local/share/icons/hicolor"
missing=""
for size in 16 22 24 32 48 64 128 256; do
    for name in breezekeys-target breezekeys-target-connected; do
        f="$ICON_ROOT/${size}x${size}/apps/$name.png"
        if [ ! -f "$f" ] || ! head -c 8 "$f" | grep -q "PNG"; then
            missing="$missing ${size}x${size}/$name"
        fi
    done
done
if [ -z "$missing" ]; then
    ok "16 hicolor tray icons generated (16..256 px, waiting + connected)"
else
    bad "tray icons missing/invalid:$missing"
fi
if command -v python3 >/dev/null 2>&1 && python3 -c "import PIL" 2>/dev/null; then
    if python3 - "$ICON_ROOT/22x22/apps" <<'PY'
import sys
from PIL import Image
d = sys.argv[1]
w = Image.open(f"{d}/breezekeys-target.png").convert("RGBA")
c = Image.open(f"{d}/breezekeys-target-connected.png").convert("RGBA")
assert w.size == (22, 22) and c.size == (22, 22)
# brand orange present, and the badge differs (orange vs green dot)
px = [p for p in w.getdata() if p[3] > 200]
assert any(p[0] > 180 and 60 <= p[1] <= 190 and p[2] < 90 for p in px), "no brand orange"
wb = w.getpixel((17, 17)); cb = c.getpixel((17, 17))
assert cb[1] > wb[1] + 40, f"badge colour unchanged: {wb} vs {cb}"
PY
    then
        ok "tray icon pixels: brand orange + distinct waiting/connected badge"
    else
        bad "tray icon pixel check failed"
    fi
fi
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

# 3. .deb package ---------------------------------------------------------
say "== .deb package =="
DEB_OUT="$WORK/dist"
if ! command -v dpkg-deb >/dev/null 2>&1; then
    bad "dpkg-deb missing (apt install dpkg-dev)"
else
    if bash "$ROOT/packaging/linux/build-deb.sh" --no-build --binary "$BIN" \
        --out "$DEB_OUT" --version v0.9.0-rc.3 >>"$LOG" 2>&1; then
        ok "build-deb.sh built the package (v0.9.0-rc.3 -> deb version 0.9.0~rc.3)"
    else
        bad "build-deb.sh failed"
    fi
    DEB="$(ls "$DEB_OUT"/breezekeys-target_0.9.0~rc.3_*.deb 2>/dev/null | head -1)"
    if [ -n "$DEB" ] && [ -f "$DEB" ]; then
        ok "deb artifact $(basename "$DEB") ($(du -h "$DEB" | cut -f1))"
    else
        bad "deb artifact missing"
    fi
    if [ -n "$DEB" ] && [ "$(stat -c %s "$DEB")" -gt 1000000 ]; then
        ok "deb embeds the release binary (> 1 MB)"
    else
        bad "deb unexpectedly small"
    fi
    CTRL="$WORK/deb-control"
    rm -rf "$CTRL"
    if dpkg-deb -e "$DEB" "$CTRL" >>"$LOG" 2>&1; then ok "dpkg-deb -e control dir"; else bad "cannot extract control"; fi
    for field in Package Version Architecture Maintainer Depends Installed-Size Section Priority Description; do
        if grep -Eq "^$field: " "$CTRL/control"; then
            ok "control field $field"
        else
            bad "control field $field missing"
        fi
    done
    if grep -Fxq "/etc/udev/rules.d/60-uinput-wifihid.rules" "$CTRL/conffiles"; then
        ok "udev rule registered as a conffile"
    else
        bad "conffiles entry missing"
    fi
    if [ -x "$CTRL/postinst" ] && [ -x "$CTRL/postrm" ]; then
        ok "maintainer scripts installed executable"
    else
        bad "postinst/postrm missing or not executable"
    fi
    for needle in "usermod -aG input" "udevadm control --reload-rules"; do
        if grep -Fq "$needle" "$CTRL/postinst"; then
            ok "postinst mentions: $needle"
        else
            bad "postinst lost: $needle"
        fi
    done
    CONTENTS="$WORK/deb-contents"
    if dpkg-deb -c "$DEB" >"$CONTENTS" 2>>"$LOG"; then ok "dpkg-deb -c contents"; else bad "dpkg-deb -c failed"; fi
    for path in \
        "./usr/bin/wifihid-target" \
        "./usr/share/applications/breezekeys-target.desktop" \
        "./usr/share/icons/hicolor/512x512/apps/wifihid-target.png" \
        "./etc/udev/rules.d/60-uinput-wifihid.rules" \
        "./usr/share/doc/breezekeys-target/README.Debian" \
        "./usr/share/doc/breezekeys-target/copyright" \
        "./usr/share/doc/breezekeys-target/LICENSE" \
        "./usr/share/doc/breezekeys-target/changelog.gz" \
        "./usr/share/icons/hicolor/22x22/apps/breezekeys-target.png" \
        "./usr/share/icons/hicolor/22x22/apps/breezekeys-target-connected.png" \
        "./usr/share/icons/hicolor/256x256/apps/breezekeys-target-connected.png"; do
        if grep -Fq "$path" "$CONTENTS"; then ok "deb contains $path"; else bad "deb missing $path"; fi
    done
    n_icons="$(grep -c 'usr/share/icons/hicolor/.*/apps/breezekeys-target.*\.png' "$CONTENTS")"
    if [ "$n_icons" = 16 ]; then
        ok "deb ships 16 tray theme icons (8 sizes × waiting/connected)"
    else
        bad "deb tray icon count: $n_icons (expected 16)"
    fi
    if grep -Eq '^-rwxr-xr-x .*/usr/bin/wifihid-target$' "$CONTENTS"; then
        ok "deb binary is 0755"
    else
        bad "deb binary mode is not 0755"
    fi
    if grep -Eq '^drwxr-xr-x .*/$' "$CONTENTS"; then ok "deb root entry is 0755"; else bad "deb root entry mode"; fi
    EXTRACT="$WORK/deb-root"
    rm -rf "$EXTRACT"
    if dpkg-deb -x "$DEB" "$EXTRACT" >>"$LOG" 2>&1; then ok "dpkg-deb -x payload"; else bad "dpkg-deb -x failed"; fi
    if HOME="$HOMEDIR" "$EXTRACT/usr/bin/wifihid-target" --help >/dev/null 2>&1; then
        ok "packaged binary runs --help"
    else
        bad "packaged binary --help failed"
    fi
    if command -v desktop-file-validate >/dev/null 2>&1; then
        if desktop-file-validate "$EXTRACT/usr/share/applications/breezekeys-target.desktop" >>"$LOG" 2>&1; then
            ok "packaged launcher passes desktop-file-validate"
        else
            bad "packaged launcher invalid"
        fi
    fi
    if sh "$CTRL/postinst" configure >/dev/null 2>&1; then
        ok "non-root postinst configure exits 0 (root-only steps skipped)"
    else
        bad "non-root postinst configure failed"
    fi
fi

# 4. CLI contract ----------------------------------------------------------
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
ICON_DUMP="$WORK/icons-dump"
rm -rf "$ICON_DUMP"
if HOME="$HOMEDIR" "$BIN_DST" --dump-icons "$ICON_DUMP" >/dev/null 2>&1 \
    && [ -f "$ICON_DUMP/22x22/apps/breezekeys-target.png" ] \
    && [ -f "$ICON_DUMP/22x22/apps/breezekeys-target-connected.png" ]; then
    ok "--dump-icons writes waiting + connected theme icons"
else
    bad "--dump-icons failed"
fi

# 5. first launch: log redirection, PSK, listening -------------------------
say "== first launch =="
dbus-daemon --session --print-address=1 --nofork >"$BUSFILE" 2>/dev/null &
BUS_PID=$!
i=0
while [ ! -s "$BUSFILE" ] && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
ADDR="$(head -1 "$BUSFILE")"
if printf '%s' "$ADDR" | grep -Fq 'unix:'; then ok "private dbus-daemon up"; else bad "dbus-daemon address missing"; fi

DBUS_SESSION_BUS_ADDRESS="$ADDR" "$BIN_DST" --port 37651 --name P9-Linux-Target $INJECT_FLAG $INSTANCE_FLAG >/dev/null 2>&1 &
PID1=$!
if wait_log "$TARGET_LOG" "[pc] wifihid PC target listening on 0.0.0.0:37651" 10; then
    ok "log redirected to \$XDG_STATE_HOME/wifihid/wifihid-target.log and listening"
else
    bad "target log/listening not reached"
fi
if [ -n "$INJECT_FLAG" ] && grep -Fq '[pc] WARNING: --no-inject' "$TARGET_LOG"; then
    ok "--no-inject warning logged (protocol/tray only, no injection)"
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
ENDPOINT="$(grep -o 'endpoint [0-9.]*:[0-9]*' "$TARGET_LOG" | tail -1 | sed 's/endpoint //')"
HOST="${ENDPOINT%:*}"
[ "$HOST" = "0.0.0.0" ] && HOST="127.0.0.1"
URI="wifihid://$HOST:37651/?psk=$PSK&bus=virtual&enc=1"
if [ -n "$HOST" ]; then ok "startup log advertises the LAN endpoint ($HOST:37651)"; else bad "endpoint missing from log"; fi
if grep -Fq "psk=$PSK" "$TARGET_LOG" || grep -Fq 'wifihid://' "$TARGET_LOG"; then
    bad "pairing URI/PSK leaked into the log"
else
    ok "pairing URI/PSK not written to the log"
fi

# 5b. degradation: no session bus -> console mode, target still serves ------
say "== no tray host (degradation) =="
DEG_STATE="$WORK/deg-state"
DEG_LOG="$DEG_STATE/wifihid-target.log"
deg_before="$(wc -l <"$DEG_LOG" 2>/dev/null || echo 0)"
DBUS_SESSION_BUS_ADDRESS="unix:path=$WORK/no-such-bus" "$BIN_DST" \
    --port 37664 --name P9-NoTray --state-dir "$DEG_STATE" $INJECT_FLAG --instance "verify-deg-$$" >/dev/null 2>&1 &
DEG_PID=$!
if wait_log "$DEG_LOG" "[pc] wifihid PC target listening on 0.0.0.0:37664" 10; then
    ok "no session bus: target keeps running and listening (console-friendly)"
else
    bad "no session bus: target did not start"
fi
if grep -Fq '[target] WARN: system tray unavailable' "$DEG_LOG"; then
    ok "no session bus: tray failure is a WARN, not a fatal error"
else
    bad "no session bus: degradation WARN missing"
fi
if grep -Fq '[target] tray unavailable: pairing endpoint' "$DEG_LOG"; then
    ok "no session bus: log prints only endpoint + hint"
else
    bad "no session bus: endpoint hint missing"
fi
if grep -Fq '[target] pairing URI (no tray):' "$DEG_LOG"; then
    bad "no session bus: pairing URI leaked into the log file"
else
    ok "no session bus: pairing URI/PSK not written to the log"
fi
if kill -0 "$DEG_PID" 2>/dev/null; then ok "no session bus: process still alive"; else bad "no session bus: process exited"; fi
kill -TERM "$DEG_PID" 2>/dev/null
wait "$DEG_PID" 2>/dev/null
DEG_PID=""

# 5c. same degradation with --console: URI + terminal QR on the terminal only.
CONS_LOG="$WORK/deg-console.out"
CONS_STATE="$WORK/deg-console-state"
DBUS_SESSION_BUS_ADDRESS="unix:path=$WORK/no-such-bus" "$BIN_DST" \
    --console --port 37667 --name P9-NoTrayConsole --state-dir "$CONS_STATE" \
    $INJECT_FLAG --instance "verify-degc-$$" >"$CONS_LOG" 2>&1 &
DEG_PID=$!
if wait_log "$CONS_LOG" "[pc] wifihid PC target listening on 0.0.0.0:37667" 10; then
    ok "--console: target keeps running and listening"
else
    bad "--console: target did not start"
fi
if grep -Eq '\[target\] pairing URI \(no tray\): wifihid://.*[?&]psk=[0-9a-f]{64}' "$CONS_LOG"; then
    ok "--console: pairing URI + PSK printed on the terminal"
else
    bad "--console: pairing URI missing on the terminal"
fi
if grep -Fq '▀' "$CONS_LOG"; then
    ok "--console: terminal QR rendered"
else
    bad "--console: terminal QR missing"
fi
if kill -0 "$DEG_PID" 2>/dev/null; then ok "--console: process still alive"; else bad "--console: process exited"; fi
kill -TERM "$DEG_PID" 2>/dev/null
wait "$DEG_PID" 2>/dev/null
DEG_PID=""

# 6. single instance -------------------------------------------------------
say "== single instance =="
out="$(DBUS_SESSION_BUS_ADDRESS="$ADDR" timeout 10 "$BIN_DST" --port 37651 $INSTANCE_FLAG 2>&1)"
rc=$?
if [ "$rc" = 0 ]; then ok "second launch exited 0 (no second server)"; else bad "second launch exit code $rc"; fi
if printf '%s' "$out" | grep -Fq 'another instance is already running'; then
    ok "second launch reported the running instance"
else
    bad "second launch message missing"
fi
if wait_log "$TARGET_LOG" "[target] activation request from another launch" 6 \
    && wait_log "$TARGET_LOG" "[tray] pairing QR ready on" 6; then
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
if [ "$(test_target_pids)" = 1 ]; then ok "exactly one wifihid-target process (this instance)"; else bad "process count $(test_target_pids)"; fi
if command -v ss >/dev/null 2>&1; then
    n="$(ss -H -ltn 'sport = :37651' 2>/dev/null | wc -l)"
    if [ "$n" = 1 ]; then ok "exactly one TCP listener on :37651"; else bad "listener count $n"; fi
else
    say "NOTE ss not installed; listener count check skipped"
fi

# 7. graceful shutdown (SIGTERM) ------------------------------------------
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

# 8. PSK reuse + SIGINT ----------------------------------------------------
say "== restart (PSK reuse) + SIGINT =="
before="$(wc -l <"$TARGET_LOG")"
DBUS_SESSION_BUS_ADDRESS="$ADDR" "$BIN_DST" --port 37651 --name P9-Linux-Target $INJECT_FLAG $INSTANCE_FLAG >/dev/null 2>&1 &
PID1=$!
if wait_log "$TARGET_LOG" "[target] reusing saved PSK" 10; then
    ok "restart reuses the saved PSK"
else
    bad "PSK reuse log missing"
fi
ENDPOINT2="$(grep -o 'endpoint [0-9.]*:[0-9]*' "$TARGET_LOG" | tail -1 | sed 's/endpoint //')"
HOST2="${ENDPOINT2%:*}"
[ "$HOST2" = "0.0.0.0" ] && HOST2="127.0.0.1"
URI2="wifihid://$HOST2:37651/?psk=$PSK&bus=virtual&enc=1"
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

# 9. installed tree (evidence) --------------------------------------------
say "== installed tree =="
(cd "$HOMEDIR" && find . -path ./.local/state/wifihid/wifihid-runtime -prune -o -print | sort) | tee -a "$LOG"

# 10. uninstall (keep PSK) --------------------------------------------------
say "== uninstall.sh (keep state) =="
bash "$ROOT/packaging/linux/uninstall.sh" --keep-udev 2>&1 | tee -a "$LOG"
rc=${PIPESTATUS[0]}
if [ "$rc" = 0 ]; then ok "uninstall.sh exited 0"; else bad "uninstall.sh exited $rc"; fi
for f in "$BIN_DST" "$APP_FILE" "$AUTOSTART_FILE" "$SHORTCUT_FILE" "$ICON" \
    "$HOMEDIR/.local/share/icons/hicolor/22x22/apps/breezekeys-target.png" \
    "$HOMEDIR/.local/share/icons/hicolor/22x22/apps/breezekeys-target-connected.png" \
    "$HOMEDIR/.local/share/icons/hicolor/256x256/apps/breezekeys-target.png"; do
    if [ ! -e "$f" ]; then ok "removed: ${f#"$HOMEDIR"/}"; else bad "still present: ${f#"$HOMEDIR"/}"; fi
done
if [ -f "$PSK_FILE" ]; then ok "state dir kept (PSK + log survive uninstall)"; else bad "PSK deleted by default uninstall"; fi

# 11. reinstall + uninstall --purge ---------------------------------------
say "== reinstall + uninstall.sh --purge =="
bash "$ROOT/packaging/linux/install.sh" --binary "$BIN" --no-udev >/dev/null 2>&1
rc=$?
if [ "$rc" = 0 ]; then ok "reinstall for --purge test"; else bad "reinstall failed"; fi
bash "$ROOT/packaging/linux/uninstall.sh" --keep-udev --purge 2>&1 | tee -a "$LOG"
rc=${PIPESTATUS[0]}
if [ "$rc" = 0 ]; then ok "uninstall --purge exited 0"; else bad "uninstall --purge exited $rc"; fi
if [ ! -d "$STATE_DIR" ]; then ok "state dir (PSK + logs) removed by --purge"; else bad "state dir not purged"; fi
if [ ! -e "$BIN_DST" ]; then ok "binary removed after --purge run"; else bad "binary still present"; fi

# 12. no leftovers ---------------------------------------------------------
kill -9 "$BUS_PID" 2>/dev/null
wait "$BUS_PID" 2>/dev/null
BUS_PID=""
if [ "$(test_target_pids)" = 0 ]; then ok "no wifihid-target process left"; else bad "leftover target process"; fi

say ""
if [ "$FAIL" = 0 ]; then
    say "PASS linux desktop packaging verification ($PASS PASS / 0 FAIL)"
    exit 0
fi
say "FAIL linux desktop packaging verification ($PASS PASS / $FAIL FAIL)"
exit 1
