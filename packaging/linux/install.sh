#!/usr/bin/env bash
# BreezeKeys Linux desktop installer.
#
# Installs the tray-first target (`wifihid-target`) for the current user:
#
#   ~/.local/bin/wifihid-target                                   (executable)
#   ~/.local/share/applications/wifihid-target.desktop            (app menu entry)
#   ~/.local/share/icons/hicolor/512x512/apps/wifihid-target.png (icon)
#   /etc/udev/rules.d/60-uinput-wifihid.rules                     (root, /dev/uinput)
#
# Optionally (see flags below) adds an autostart entry and a desktop shortcut.
# Nothing outside $HOME is touched unless the udev step runs (root/sudo).
#
# Usage: packaging/linux/install.sh [options]
#   --binary <path>      wifihid-target binary (default sender/target/release/wifihid-target)
#   --prefix <dir>       install prefix (default $PREFIX or ~/.local)
#   --no-udev            do not touch /etc/udev (rule + input group)
#   --autostart          log in and start the target automatically
#   --shortcut           copy a launcher to the desktop directory
#   -h | --help          this help
#
# Build the binary first:  cd sender && cargo build --release
set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SELF_DIR/../.." && pwd)"

PREFIX="${PREFIX:-$HOME/.local}"
BIN_SRC="$ROOT/sender/target/release/wifihid-target"
DO_UDEV=1
DO_AUTOSTART=0
DO_SHORTCUT=0

usage() {
    sed -n '/^# Usage:/,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;p}' "${BASH_SOURCE[0]}"
}

die() {
    printf 'ERROR: %s\n' "$*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    case "$1" in
        --binary) [ $# -ge 2 ] || die "--binary requires a path"; BIN_SRC="$2"; shift 2 ;;
        --prefix) [ $# -ge 2 ] || die "--prefix requires a directory"; PREFIX="$2"; shift 2 ;;
        --no-udev) DO_UDEV=0; shift ;;
        --autostart) DO_AUTOSTART=1; shift ;;
        --shortcut) DO_SHORTCUT=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
done

[ -x "$BIN_SRC" ] || die "target binary not found: $BIN_SRC
build it first:  cd \"$ROOT/sender\" && cargo build --release"

TARGET_USER="${SUDO_USER:-${USER:-$(id -un)}}"
BIN_DIR="$PREFIX/bin"
APP_DIR="$PREFIX/share/applications"
ICON_DIR="$PREFIX/share/icons/hicolor/512x512/apps"
AUTOSTART_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/autostart"
BIN_DST="$BIN_DIR/wifihid-target"
APP_FILE="$APP_DIR/wifihid-target.desktop"
ICON_FILE="$ICON_DIR/wifihid-target.png"

printf '== BreezeKeys Linux desktop target installer ==\n'
printf '   binary: %s\n' "$BIN_SRC"
printf '   prefix: %s\n' "$PREFIX"

# 1. Executable ------------------------------------------------------------
install -d -m 755 "$BIN_DIR"
install -m 755 "$BIN_SRC" "$BIN_DST"
printf '[install] %s\n' "$BIN_DST"

# 2. Icons -----------------------------------------------------------------
install -d -m 755 "$ICON_DIR"
install -m 644 "$SELF_DIR/wifihid-target.png" "$ICON_FILE"
printf '[install] %s\n' "$ICON_FILE"
# Tray icons (brand artwork + waiting/connected badge) so the
# StatusNotifierItem `IconName` resolves through the icon theme; rendered by
# the installed binary itself, so panel art and launcher cannot drift apart.
ICON_ROOT="$PREFIX/share/icons/hicolor"
if "$BIN_DST" --dump-icons "$ICON_ROOT" >/dev/null 2>&1; then
    printf '[install] %s/<16..256>px/apps/breezekeys-target[-connected].png\n' "$ICON_ROOT"
else
    printf '[warn] could not generate tray icons (%s --dump-icons)\n' "$BIN_DST"
fi

# 3. Application-menu entry -------------------------------------------------
exec_value="\"$BIN_DST\""
tryexec_value="$BIN_DST"
template="$(cat "$SELF_DIR/wifihid-target.desktop.in")"
content="${template//@EXEC@/$exec_value}"
content="${content//@TRYEXEC@/$tryexec_value}"
install -d -m 755 "$APP_DIR"
printf '%s\n' "$content" > "$APP_FILE"
chmod 644 "$APP_FILE"
printf '[install] %s\n' "$APP_FILE"

if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$APP_FILE"
    printf '[check] desktop-file-validate: OK\n'
fi

refresh_caches() {
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" >/dev/null 2>&1 || true
    fi
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$APP_DIR" >/dev/null 2>&1 || true
    fi
}
refresh_caches

# 4. /dev/uinput access (root) ---------------------------------------------
in_input_group() {
    id -nG "$TARGET_USER" 2>/dev/null | tr ' ' '\n' | grep -qx input
}

install_udev_as_root() {
    install -m 644 "$SELF_DIR/60-uinput-wifihid.rules" \
        /etc/udev/rules.d/60-uinput-wifihid.rules
    printf '[install] /etc/udev/rules.d/60-uinput-wifihid.rules\n'
    udevadm control --reload-rules >/dev/null 2>&1 || true
    udevadm trigger >/dev/null 2>&1 || true
    modprobe uinput >/dev/null 2>&1 || true
    if in_input_group; then
        printf '[check] user %s is already in the input group\n' "$TARGET_USER"
    else
        usermod -aG input "$TARGET_USER"
        printf '[install] added %s to the input group\n' "$TARGET_USER"
        printf '[action] log out and back in (or run: newgrp input) so /dev/uinput is accessible\n'
    fi
}

if [ "$DO_UDEV" = 1 ]; then
    if [ "$(id -u)" = 0 ]; then
        install_udev_as_root
    elif command -v sudo >/dev/null 2>&1 && [ -t 0 ]; then
        printf '[install] /dev/uinput rule needs root; asking sudo...\n'
        sudo install -m 644 "$SELF_DIR/60-uinput-wifihid.rules" \
            /etc/udev/rules.d/60-uinput-wifihid.rules
        sudo udevadm control --reload-rules >/dev/null 2>&1 || true
        sudo udevadm trigger >/dev/null 2>&1 || true
        sudo modprobe uinput >/dev/null 2>&1 || true
        if in_input_group; then
            printf '[check] user %s is already in the input group\n' "$TARGET_USER"
        else
            sudo usermod -aG input "$TARGET_USER"
            printf '[install] added %s to the input group\n' "$TARGET_USER"
            printf '[action] log out and back in (or run: newgrp input) so /dev/uinput is accessible\n'
        fi
    else
        printf '[skip] not root: install the /dev/uinput rule manually:\n'
        printf '       sudo install -m 644 "%s" /etc/udev/rules.d/60-uinput-wifihid.rules\n' \
            "$SELF_DIR/60-uinput-wifihid.rules"
        printf '       sudo udevadm control --reload-rules && sudo udevadm trigger\n'
        printf '       sudo usermod -aG input "%s"   # then log out and back in\n' "$TARGET_USER"
    fi
else
    printf '[skip] --no-udev: /dev/uinput access unchanged\n'
fi

# 5. Optional autostart ----------------------------------------------------
if [ "$DO_AUTOSTART" = 1 ]; then
    install -d -m 755 "$AUTOSTART_DIR"
    printf '%s\n' "$content" > "$AUTOSTART_DIR/wifihid-target.desktop"
    chmod 644 "$AUTOSTART_DIR/wifihid-target.desktop"
    printf '[install] %s\n' "$AUTOSTART_DIR/wifihid-target.desktop"
fi

# 6. Optional desktop shortcut --------------------------------------------
if [ "$DO_SHORTCUT" = 1 ]; then
    desktop_dir=""
    if command -v xdg-user-dir >/dev/null 2>&1; then
        desktop_dir="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
    fi
    if [ -z "$desktop_dir" ] || [ "$desktop_dir" = "$HOME" ]; then
        desktop_dir="$HOME/Desktop"
    fi
    if [ -d "$desktop_dir" ]; then
        install -m 755 "$APP_FILE" "$desktop_dir/wifihid-target.desktop"
        if command -v gio >/dev/null 2>&1; then
            gio set "$desktop_dir/wifihid-target.desktop" metadata::trusted true >/dev/null 2>&1 || true
        fi
        printf '[install] %s\n' "$desktop_dir/wifihid-target.desktop"
    else
        printf '[skip] desktop directory not found (%s); use the application menu instead\n' "$desktop_dir"
    fi
fi

printf '\nDone. Launch "BreezeKeys 目标端" from the application menu (or run %s).\n' "$BIN_DST"
printf 'State dir: %s (pc_target.psk is created on first run and reused later).\n' \
    "${XDG_STATE_HOME:-$HOME/.local/state}/wifihid"
printf 'Log file:  %s/wifihid-target.log\n' "${XDG_STATE_HOME:-$HOME/.local/state}/wifihid"
printf 'A second launch does not start a second server; it opens the running instance QR window.\n'
printf 'Uninstall with: %s --prefix "%s"\n' "$SELF_DIR/uninstall.sh" "$PREFIX"
