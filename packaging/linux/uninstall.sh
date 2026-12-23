#!/usr/bin/env bash
# BreezeKeys Linux desktop uninstaller.
#
# Removes what packaging/linux/install.sh added for the current user:
#
#   ~/.local/bin/wifihid-target
#   ~/.local/share/applications/wifihid-target.desktop
#   ~/.local/share/icons/hicolor/512x512/apps/wifihid-target.png
#   ~/.config/autostart/wifihid-target.desktop        (if it exists)
#   ~/Desktop/wifihid-target.desktop                  (if it exists)
#   /etc/udev/rules.d/60-uinput-wifihid.rules         (root/sudo, unless --keep-udev)
#
# The pairing state (~/.local/state/wifihid, i.e. PSK + logs) is kept unless
# --purge is given.
#
# Usage: packaging/linux/uninstall.sh [options]
#   --prefix <dir>   install prefix (default $PREFIX or ~/.local)
#   --keep-udev      leave the /dev/uinput udev rule in place
#   --purge          also delete the state dir (PSK + logs; pairing must be redone)
#   -h | --help      this help
set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

PREFIX="${PREFIX:-$HOME/.local}"
KEEP_UDEV=0
PURGE=0

usage() {
    sed -n '/^# Usage:/,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;p}' "${BASH_SOURCE[0]}"
}

die() {
    printf 'ERROR: %s\n' "$*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) [ $# -ge 2 ] || die "--prefix requires a directory"; PREFIX="$2"; shift 2 ;;
        --keep-udev) KEEP_UDEV=1; shift ;;
        --purge) PURGE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
done

TARGET_USER="${SUDO_USER:-${USER:-$(id -un)}}"
BIN_DIR="$PREFIX/bin"
APP_DIR="$PREFIX/share/applications"
ICON_DIR="$PREFIX/share/icons/hicolor/512x512/apps"
AUTOSTART_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/autostart"
STATE_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/wifihid"

remove_file() {
    if [ -e "$1" ] || [ -L "$1" ]; then
        rm -f "$1"
        printf '[remove] %s\n' "$1"
    else
        printf '[skip]   %s (not installed)\n' "$1"
    fi
}

remove_file "$BIN_DIR/wifihid-target"
remove_file "$APP_DIR/wifihid-target.desktop"
remove_file "$ICON_DIR/wifihid-target.png"
ICON_ROOT="$PREFIX/share/icons/hicolor"
for size in 16 22 24 32 48 64 128 256; do
    remove_file "$ICON_ROOT/${size}x${size}/apps/breezekeys-target.png"
    remove_file "$ICON_ROOT/${size}x${size}/apps/breezekeys-target-connected.png"
done
remove_file "$AUTOSTART_DIR/wifihid-target.desktop"

desktop_dir=""
if command -v xdg-user-dir >/dev/null 2>&1; then
    desktop_dir="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
fi
if [ -z "$desktop_dir" ] || [ "$desktop_dir" = "$HOME" ]; then
    desktop_dir="$HOME/Desktop"
fi
remove_file "$desktop_dir/wifihid-target.desktop"

refresh_caches() {
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" >/dev/null 2>&1 || true
    fi
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$APP_DIR" >/dev/null 2>&1 || true
    fi
}
refresh_caches

RULE=/etc/udev/rules.d/60-uinput-wifihid.rules
if [ "$KEEP_UDEV" = 1 ]; then
    printf '[skip]   %s (--keep-udev)\n' "$RULE"
elif [ -e "$RULE" ]; then
    if [ "$(id -u)" = 0 ]; then
        rm -f "$RULE"
        udevadm control --reload-rules >/dev/null 2>&1 || true
        printf '[remove] %s\n' "$RULE"
    elif command -v sudo >/dev/null 2>&1 && [ -t 0 ]; then
        sudo rm -f "$RULE"
        sudo udevadm control --reload-rules >/dev/null 2>&1 || true
        printf '[remove] %s\n' "$RULE"
    else
        printf '[skip]   %s (needs root: sudo rm -f %s)\n' "$RULE" "$RULE"
    fi
else
    printf '[skip]   %s (not installed)\n' "$RULE"
fi
printf '[info]   user %s keeps input-group membership (harmless)\n' "$TARGET_USER"

if [ "$PURGE" = 1 ]; then
    if [ -d "$STATE_DIR" ]; then
        rm -rf "$STATE_DIR"
        printf '[remove] %s (PSK + logs; pairing must be redone)\n' "$STATE_DIR"
    else
        printf '[skip]   %s (not present)\n' "$STATE_DIR"
    fi
else
    printf '[keep]   %s (PSK + logs; pass --purge to delete)\n' "$STATE_DIR"
fi

printf '\nDone. BreezeKeys target removed from the desktop (running instances are not stopped).\n'
