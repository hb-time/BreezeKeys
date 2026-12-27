#!/usr/bin/env bash
# Build the Debian package for the tray-first Linux desktop target:
#
#   sudo apt install ./dist/breezekeys-target_<version>_<arch>.deb
#
# The package contains:
#   /usr/bin/wifihid-target
#   /usr/share/applications/breezekeys-target.desktop       launcher (app menu)
#   /usr/share/icons/hicolor/512x512/apps/wifihid-target.png tray/launcher icon
#   /etc/udev/rules.d/60-uinput-wifihid.rules               /dev/uinput access
#   /usr/share/doc/breezekeys-target/{copyright,LICENSE,README.Debian,…}
# and the postinst reloads udev, loads the uinput module and adds the invoking
# user (SUDO_USER/PKEXEC_UID) to the `input` group.
#
# Usage: packaging/linux/build-deb.sh [options]
#   --version <v>    deb version (default: sender/Cargo.toml `version`).
#                    A leading `v` is stripped and the first `-` becomes `~`,
#                    so v0.9.0-rc.3 -> 0.9.0~rc.3.
#   --arch <arch>    deb architecture (default: dpkg --print-architecture)
#   --binary <path>  prebuilt wifihid-target (default: sender/target/release/)
#   --out <dir>      output directory (default: <repo>/dist)
#   --no-build       fail instead of running `cargo build --release`
#   -h | --help      this help
set -euo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SELF_DIR/../.." && pwd)"
PKG=breezekeys-target
DESKTOP_ID=breezekeys-target
MAINTAINER="BreezeKeys Maintainers <breezekeys@users.noreply.github.com>"

VER=""
ARCH=""
BIN=""
OUT="$ROOT/dist"
DO_BUILD=1

usage() {
    sed -n '/^# Usage:/,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;p}' "${BASH_SOURCE[0]}"
}

die() {
    printf 'ERROR: %s\n' "$*" >&2
    exit 1
}

normalize_version() {
    local v="${1#v}"
    v="${v/-/\~}" # first dash -> tilde: 0.9.0-rc.3 -> 0.9.0~rc.3
    printf '%s' "$v"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --version) [ $# -ge 2 ] || die "--version requires a value"; VER="$(normalize_version "$2")"; shift 2 ;;
        --arch) [ $# -ge 2 ] || die "--arch requires a value"; ARCH="$2"; shift 2 ;;
        --binary) [ $# -ge 2 ] || die "--binary requires a path"; BIN="$2"; shift 2 ;;
        --out) [ $# -ge 2 ] || die "--out requires a directory"; OUT="$2"; shift 2 ;;
        --no-build) DO_BUILD=0; shift ;;
        -h | --help) usage; exit 0 ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
done

command -v dpkg-deb >/dev/null 2>&1 || die "dpkg-deb not found (apt install dpkg-dev)"

if [ -z "$VER" ]; then
    VER="$(sed -n 's/^version = "\(.*\)"$/\1/p' "$ROOT/sender/Cargo.toml" | head -1)"
    [ -n "$VER" ] || die "cannot read sender/Cargo.toml version; pass --version"
fi
case "$VER" in
    [0-9]*) ;;
    *) die "invalid deb version '$VER' (must start with a digit)" ;;
esac
printf '%s' "$VER" | grep -Eq '^[0-9][0-9A-Za-z.+~:-]*$' \
    || die "invalid deb version '$VER' (allowed: 0-9 A-Z a-z . + ~ : -)"

if [ -z "$ARCH" ]; then
    ARCH="$(dpkg --print-architecture)"
fi

[ -n "$BIN" ] || BIN="$ROOT/sender/target/release/wifihid-target"
if [ ! -x "$BIN" ]; then
    if [ "$DO_BUILD" = 1 ]; then
        printf '[build] release binary missing; running cargo build --release\n'
        (cd "$ROOT/sender" && cargo build --release)
    else
        die "target binary not found: $BIN (build it first or drop --no-build)"
    fi
fi
[ -x "$BIN" ] || die "not executable: $BIN"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

# ---- payload ------------------------------------------------------------
install -D -m 755 "$BIN" "$STAGE/usr/bin/wifihid-target"
install -D -m 644 "$SELF_DIR/deb/$DESKTOP_ID.desktop" \
    "$STAGE/usr/share/applications/$DESKTOP_ID.desktop"
install -D -m 644 "$SELF_DIR/wifihid-target.png" \
    "$STAGE/usr/share/icons/hicolor/512x512/apps/wifihid-target.png"

# Tray theme icons from the staged binary (same renderer as IconPixmap).
"$STAGE/usr/bin/wifihid-target" --dump-icons "$STAGE/usr/share/icons/hicolor" >/dev/null
for size in 16 22 24 32 48 64 128 256; do
    [ -f "$STAGE/usr/share/icons/hicolor/${size}x${size}/apps/breezekeys-target.png" ] \
        || die "tray icon ${size}px missing after --dump-icons"
    [ -f "$STAGE/usr/share/icons/hicolor/${size}x${size}/apps/breezekeys-target-connected.png" ] \
        || die "connected tray icon ${size}px missing after --dump-icons"
done
install -D -m 644 "$SELF_DIR/60-uinput-wifihid.rules" \
    "$STAGE/etc/udev/rules.d/60-uinput-wifihid.rules"

DOC="$STAGE/usr/share/doc/$PKG"
install -D -m 644 "$SELF_DIR/deb/copyright" "$DOC/copyright"
install -D -m 644 "$SELF_DIR/deb/README.Debian" "$DOC/README.Debian"
install -D -m 644 "$ROOT/LICENSE" "$DOC/LICENSE"
install -D -m 644 "$ROOT/CHANGELOG.md" "$DOC/CHANGELOG.md"

if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$STAGE/usr/share/applications/$DESKTOP_ID.desktop"
    printf '[check] desktop-file-validate: OK\n'
fi

# ---- metadata -----------------------------------------------------------
# `mktemp -d` creates 0700; the package root entry must not leak that mode.
chmod 755 "$STAGE"
install -d -m 755 "$STAGE/DEBIAN"
printf '%s\n' "/etc/udev/rules.d/60-uinput-wifihid.rules" >"$STAGE/DEBIAN/conffiles"
chmod 644 "$STAGE/DEBIAN/conffiles"

install -D -m 755 "$SELF_DIR/deb/postinst" "$STAGE/DEBIAN/postinst"
install -D -m 755 "$SELF_DIR/deb/postrm" "$STAGE/DEBIAN/postrm"

{
    printf '%s (%s) unstable; urgency=medium\n\n' "$PKG" "$VER"
    printf '  * Upstream build from https://github.com/hb-time/BreezeKeys\n\n'
    printf ' -- %s  %s\n' "$MAINTAINER" "$(date -R)"
} | gzip -9n >"$DOC/changelog.gz"
chmod 644 "$DOC/changelog.gz"

SIZE="$(du -sk "$STAGE" | cut -f1)"

# Derive the real shared-library floor from the binary when dpkg-dev is
# available (correct `libc6 (>= x)` instead of an unversioned guess); fall back
# to the plain package names otherwise.
DEPENDS="libc6, libgcc-s1"
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    SHLIBS_DIR="$(mktemp -d)"
    mkdir -p "$SHLIBS_DIR/debian"
    printf 'Source: breezekeys\n\nPackage: %s\nArchitecture: any\n' "$PKG" >"$SHLIBS_DIR/debian/control"
    if DERIVED="$(cd "$SHLIBS_DIR" && dpkg-shlibdeps -O -e"$BIN" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')" && [ -n "$DERIVED" ]; then
        DEPENDS="$DERIVED"
    fi
    rm -rf "$SHLIBS_DIR"
fi

cat >"$STAGE/DEBIAN/control" <<EOF
Package: $PKG
Version: $VER
Architecture: $ARCH
Maintainer: $MAINTAINER
Installed-Size: $SIZE
Depends: $DEPENDS
Recommends: wl-clipboard | xclip | xsel, wtype, xdotool, dbus
Section: utils
Priority: optional
Homepage: https://github.com/hb-time/BreezeKeys
Description: BreezeKeys desktop target (tray icon, pairing QR, virtual input)
 Pairs a phone or an ESP32-C3 controller over the LAN and turns this computer
 into a keyboard/mouse host. The tray-first target listens on TCP (Wire
 Protocol v1, HMAC-SHA256 authentication, optional ChaCha20-Poly1305 record
 layer), shows the pairing QR code and injects reports through /dev/uinput.
 .
 The tray menu matches the Windows target: status line, show pairing QR, copy
 pairing URI, quit; left-click opens the QR, middle-click copies the URI.
 A second launch asks the running instance to show its QR instead of starting
 a second server.
EOF
chmod 644 "$STAGE/DEBIAN/control"

# ---- build --------------------------------------------------------------
mkdir -p "$OUT"
DEB="$OUT/${PKG}_${VER}_${ARCH}.deb"
rm -f "$DEB"
dpkg-deb --root-owner-group -Zxz --build "$STAGE" "$DEB" >/dev/null

printf '[deb] %s (%s)\n' "$DEB" "$(du -h "$DEB" | cut -f1)"
printf '[deb] version=%s arch=%s installed-size=%sKB depends=%s\n' "$VER" "$ARCH" "$SIZE" "$DEPENDS"
printf '[deb] install: sudo apt install "%s"\n' "$DEB"
printf '[deb] inspect: dpkg-deb -I "%s"; dpkg-deb -c "%s"\n' "$DEB" "$DEB"
