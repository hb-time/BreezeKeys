#!/usr/bin/env python3
"""Verify a detached BreezeKeys OTA manifest signature (deployment check)."""
import argparse
import base64
import sys
from pathlib import Path

try:
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
except ImportError:
    sys.exit("error: install 'cryptography' (pip install cryptography)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", type=Path, required=True)
    ap.add_argument("--sig", type=Path, required=True)
    ap.add_argument("--pub", required=True, help="64-hex Ed25519 public key")
    args = ap.parse_args()

    if len(args.pub) != 64:
        sys.exit("error: public key must be 64 hex chars")
    pub = Ed25519PublicKey.from_public_bytes(bytes.fromhex(args.pub))
    manifest = args.manifest.read_bytes()
    signature = base64.b64decode(args.sig.read_text().strip())
    try:
        pub.verify(signature, manifest)
    except InvalidSignature:
        sys.exit("FAIL: manifest signature does not match the public key")
    except Exception as exc:  # malformed base64/key
        sys.exit(f"FAIL: {exc}")
    print(f"OK: {args.manifest} ({len(manifest)} bytes) signed by {args.pub}")


if __name__ == "__main__":
    main()
