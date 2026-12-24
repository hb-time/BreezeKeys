#!/usr/bin/env python3
"""Build and sign a BreezeKeys ESP32-C3 OTA release manifest.

The manifest is signed with an Ed25519 private key that must never live in the
repository. The firmware only embeds the matching public key
(WH_OTA_PUBKEY_HEX). The detached signature covers the exact manifest bytes, so
the device verifies `manifest.json.sig` against the downloaded
`manifest.json` before parsing it.

Example (release key in a file outside the repo):

  python3 tools/ota/build_manifest.py \
    --app esp/.pio/build/esp32c3/firmware.bin \
    --version 0.11.0 --build 2026-12-24 --channel beta \
    --hardware esp32-c3-devkitm-1,esp32-c3-devkitc-02 \
    --url https://downloads.example.org/breezekeys/firmware-0.11.0.bin \
    --key ~/.config/breezekeys/ota-release-key.pem \
    --out dist/ota

Outputs: manifest.json, manifest.json.sig, firmware-<version>.bin (copy),
manifest.pub (public key hex for -DWH_OTA_PUBKEY_HEX=...).
"""
import argparse
import base64
import hashlib
import json
import shutil
import sys
from pathlib import Path

try:
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
except ImportError:  # pragma: no cover - CI installs cryptography explicitly
    sys.exit("error: this tool needs the 'cryptography' package "
             "(pip install cryptography)")


def die(msg: str) -> None:
    sys.exit(f"error: {msg}")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True, type=Path, help="app-only firmware.bin")
    ap.add_argument("--version", required=True,
                    help="release version, e.g. 0.11.0 (must be > device version)")
    ap.add_argument("--build", default="", help="build id (date / CI run id)")
    ap.add_argument("--channel", choices=("stable", "beta"), default="beta")
    ap.add_argument("--chip", default="esp32c3")
    ap.add_argument("--hardware", default="esp32-c3-devkitm-1",
                    help="comma-separated compatible hardware ids")
    ap.add_argument("--url", required=True, help="HTTPS URL of the app-only bin")
    ap.add_argument("--notes", default="")
    ap.add_argument("--key", required=True, type=Path,
                    help="Ed25519 private key (PKCS#8 PEM) outside the repo")
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()

    if not args.app.is_file() or args.app.stat().st_size == 0:
        die(f"{args.app} is missing or empty")
    if not args.url.startswith("https://"):
        die("--url must be https://")
    if not args.key.is_file():
        die(f"signing key {args.key} not found")

    raw = args.app.read_bytes()
    sha256 = hashlib.sha256(raw).hexdigest()
    payload = {
        "schema": "breezekeys.ota.v1",
        "version": args.version,
        "build": args.build,
        "channel": args.channel,
        "chip": args.chip,
        "hardware": [h.strip() for h in args.hardware.split(",") if h.strip()],
        "size": len(raw),
        "sha256": sha256,
        "url": args.url,
        "notes": args.notes,
    }
    # Stable, human-readable bytes: the signature covers exactly this file.
    manifest = (json.dumps(payload, indent=2, ensure_ascii=False) + "\n").encode("utf-8")

    key = serialization.load_pem_private_key(args.key.read_bytes(), password=None)
    if not isinstance(key, Ed25519PrivateKey):
        die("signing key is not Ed25519")
    signature = key.sign(manifest)
    public = key.public_key().public_bytes(
        serialization.Encoding.Raw, serialization.PublicFormat.Raw
    )

    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "manifest.json").write_bytes(manifest)
    (args.out / "manifest.json.sig").write_text(
        base64.b64encode(signature).decode("ascii") + "\n", encoding="ascii"
    )
    (args.out / "manifest.pub").write_text(public.hex() + "\n", encoding="ascii")
    shutil.copy2(args.app, args.out / f"firmware-{args.version}.bin")

    # Self-check: the tool must never emit a manifest the firmware would reject.
    try:
        key.public_key().verify(signature, manifest)
    except Exception:
        die("signature self-check failed")
    print(f"app        {args.app} ({len(raw)} bytes)")
    print(f"sha256     {sha256}")
    print(f"version    {args.version} ({args.channel})")
    print(f"public key {public.hex()}  (override firmware with "
          f"-DWH_OTA_PUBKEY_HEX=\"{public.hex()}\")")
    print(f"output     {args.out}/manifest.json + manifest.json.sig")


if __name__ == "__main__":
    main()
