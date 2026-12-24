#!/usr/bin/env python3
"""Build the one-time USB-serial migration package for old (factory-only) devices.

Only devices that still have the old single-app partition table need this.
The package contains the new bootloader, partition table, an empty otadata and
the app, plus a flash script that writes them at their individual offsets.
It deliberately does NOT produce a single merged image and does NOT erase the
flash: a merged 0x0 image would overwrite the NVS page (0x9000) and destroy
Wi-Fi credentials, keyboard pairing and the host table.
"""
import argparse
import hashlib
import shutil
import sys
from pathlib import Path


def die(msg: str) -> None:
    sys.exit(f"error: {msg}")


def parse_table(path: Path) -> dict[str, tuple[int, int]]:
    out: dict[str, tuple[int, int]] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        cols = [c.strip() for c in line.split(",")]
        if len(cols) < 5:
            die(f"bad partition line {raw!r}")
        out[cols[0]] = (int(cols[3], 0), int(cols[4], 0))
    return out


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", type=Path, default=Path("esp/.pio/build/esp32c3"))
    ap.add_argument("--table", type=Path, default=Path("esp/partitions.csv"))
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", type=Path, default=Path("dist/ota"))
    args = ap.parse_args()

    table = parse_table(args.table)
    for need in ("nvs", "otadata", "ota_0", "ota_1"):
        if need not in table:
            die(f"partition table is missing {need}")

    boot = args.build_dir / "bootloader.bin"
    parts = args.build_dir / "partitions.bin"
    otadata = args.build_dir / "ota_data_initial.bin"
    app = args.build_dir / "firmware.bin"
    for f in (boot, parts, app):
        if not f.is_file():
            die(f"{f} missing; build with `pio run -e esp32c3` first")
    if not otadata.is_file():
        otadata.write_bytes(b"\xff" * table["otadata"][1])

    out = args.out / f"usb-migration-{args.version}"
    out.mkdir(parents=True, exist_ok=True)
    for src, name in ((boot, "bootloader.bin"), (parts, "partition-table.bin"),
                      (otadata, "ota_data_initial.bin"), (app, "app.bin")):
        shutil.copy2(src, out / name)

    app_ota = args.out / f"breezekeys-firmware-{args.version}-app.bin"
    shutil.copy2(app, app_ota)

    script = """#!/usr/bin/env bash
set -euo pipefail
PORT="${1:?usage: ./flash_usb.sh <serial-port>}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ESPTOOL="${ESPTOOL:-python3 -m esptool}"

# IMPORTANT: no erase_flash and no merged 0x0 image. The individual writes
# leave NVS (0x9000) untouched, preserving Wi-Fi and paired keyboards/hosts.
$ESPTOOL --chip esp32c3 --port "$PORT" --baud 460800 \\
  write_flash --flash_mode dio --flash_size 4MB \\
  0x0 "$HERE/bootloader.bin" \\
  0x8000 "$HERE/partition-table.bin" \\
  0xf000 "$HERE/ota_data_initial.bin" \\
  0x20000 "$HERE/app.bin"

echo "Migration image flashed. The device boots ota_0; later updates use the app-only OTA package."
echo "A truly clean install (wipes pairing/Wi-Fi) is a separate, explicit erase_flash step."
"""
    (out / "flash_usb.sh").write_text(script, encoding="utf-8")
    (out / "flash_usb.sh").chmod(0o755)

    lines = []
    for f in sorted(out.glob("*")):
        if f.is_file() and f.name != "SHA256SUMS":
            lines.append(f"{hashlib.sha256(f.read_bytes()).hexdigest()}  {f.name}")
    lines.append(f"{hashlib.sha256(app_ota.read_bytes()).hexdigest()}  {app_ota.name}")
    (out / "SHA256SUMS").write_text("\n".join(lines) + "\n", encoding="utf-8")

    print(f"USB migration package: {out} ({app.stat().st_size} B app)")
    print(f"OTA app-only image  : {app_ota}")
    print("Flash the migration package over USB once; keep NVS (no erase_flash).")


if __name__ == "__main__":
    main()
