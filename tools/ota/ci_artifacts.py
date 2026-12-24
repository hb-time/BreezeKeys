#!/usr/bin/env python3
"""CI-only OTA packaging: build a signed manifest with an ephemeral key.

This proves the manifest/signing flow on every CI run without ever shipping a
private key or a trusted public key: the key is generated in a temporary
directory and the artifacts are clearly marked CI. Real releases pass the
long-lived key from the `OTA_SIGNING_KEY` secret to build_manifest.py and set
`WH_OTA_PUBKEY_HEX` to the matching public key when building the firmware.
"""
import argparse
import base64
import subprocess
import sys
import tempfile
from pathlib import Path

try:
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
except ImportError:
    sys.exit("error: install 'cryptography' (pip install cryptography)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True, type=Path)
    ap.add_argument("--version", required=True)
    ap.add_argument("--build", default="ci")
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--url", default="https://ci.invalid/breezekeys/firmware.bin")
    args = ap.parse_args()

    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        key = Ed25519PrivateKey.generate()
        key_path = Path(tmp) / "ci-key.pem"
        key_path.write_bytes(
            key.private_bytes(
                serialization.Encoding.PEM,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            )
        )
        subprocess.run(
            [
                sys.executable,
                str(Path(__file__).with_name("build_manifest.py")),
                "--app", str(args.app),
                "--version", args.version,
                "--build", args.build,
                "--channel", "beta",
                "--url", args.url,
                "--notes", "CI manifest (ephemeral key, not for release)",
                "--key", str(key_path),
                "--out", str(args.out),
            ],
            check=True,
        )

    manifest = (args.out / "manifest.json").read_bytes()
    sig = base64.b64decode((args.out / "manifest.json.sig").read_text().strip())
    pub = key.public_key()
    pub.verify(sig, manifest)  # raises on a bad signature
    pub_hex = pub.public_bytes(
        serialization.Encoding.Raw, serialization.PublicFormat.Raw
    ).hex()
    print(f"CI signature verified, ephemeral public key {pub_hex}")


if __name__ == "__main__":
    main()
