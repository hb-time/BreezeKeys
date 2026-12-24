#!/usr/bin/env python3
"""Validate the ESP32-C3 A/B partition layout and the built app image size.

Fails CI when the layout would make OTA unsafe (missing otadata, unequal slots,
misaligned offsets, no rollback in sdkconfig) or when the app no longer fits the
inactive slot with the required headroom.
"""
import argparse
import sys
from pathlib import Path

FLASH_SIZE = 0x400000  # 4 MB
MIN_ALIGN = 0x10000
MAX_SLOT_PERCENT = 90.0
MIN_HEADROOM = 0x1000  # what wh_ota_check_fields() reserves


def die(msg: str) -> None:
    sys.exit(f"error: {msg}")


def parse_table(path: Path) -> dict[str, dict[str, int | str]]:
    entries: dict[str, dict[str, int | str]] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        cols = [c.strip() for c in line.split(",")]
        if len(cols) < 5:
            die(f"bad partition line: {raw!r}")
        name, ptype, subtype, offset, size = cols[0], cols[1], cols[2], cols[3], cols[4]
        if not offset or not size:
            die(f"explicit offset/size required for {name}")
        entries[name] = {
            "type": ptype,
            "subtype": subtype,
            "offset": int(offset, 0),
            "size": int(size, 0),
        }
    return entries


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--table", type=Path, default=Path("esp/partitions.csv"))
    ap.add_argument("--app", type=Path, default=Path("esp/.pio/build/esp32c3/firmware.bin"))
    ap.add_argument("--sdkconfig", type=Path, default=Path("esp/sdkconfig.defaults"))
    args = ap.parse_args()

    table = parse_table(args.table)
    for need in ("nvs", "otadata", "ota_0", "ota_1"):
        if need not in table:
            die(f"partition table is missing {need}")
    o0, o1 = table["ota_0"], table["ota_1"]
    if o0["subtype"] != "ota_0" or o1["subtype"] != "ota_1":
        die("app slots must use subtypes ota_0 / ota_1")
    if o0["size"] != o1["size"]:
        die("OTA slots must be the same size")
    if o0["offset"] % MIN_ALIGN or o1["offset"] % MIN_ALIGN:
        die("OTA offsets must be 64 KB aligned")
    if o0["offset"] + o0["size"] != o1["offset"]:
        die("ota_1 must immediately follow ota_0")
    if o1["offset"] + o1["size"] > FLASH_SIZE:
        die("partition table exceeds the 4 MB flash")
    if table["otadata"]["size"] != 0x2000:
        die("otadata must be 0x2000 bytes")
    if table["otadata"]["offset"] + table["otadata"]["size"] > o0["offset"]:
        die("otadata overlaps ota_0")

    sdk = args.sdkconfig.read_text(encoding="utf-8")
    if "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y" not in sdk:
        die("sdkconfig.defaults must enable CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE")
    if "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y" not in sdk:
        die("sdkconfig.defaults must enable the CA bundle (TLS verification)")

    if not args.app.is_file():
        die(f"app image {args.app} not found (build first)")
    app = args.app.stat().st_size
    slot = int(o0["size"])
    if slot - app < MIN_HEADROOM:
        die(f"app {app} B leaves no OTA margin in a {slot} B slot")
    used = app * 100.0 / slot
    if used > MAX_SLOT_PERCENT:
        die(f"app uses {used:.1f}% of the slot (limit {MAX_SLOT_PERCENT}%)")
    print(f"layout OK: ota_0=0x{o0['offset']:X}+0x{o0['size']:X}, "
          f"ota_1=0x{o1['offset']:X}, otadata=0x{table['otadata']['offset']:X}")
    print(f"app {app} B / slot {slot} B = {used:.1f}% (headroom {slot - app} B)")


if __name__ == "__main__":
    main()
