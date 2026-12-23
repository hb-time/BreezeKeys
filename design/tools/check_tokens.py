#!/usr/bin/env python3
"""Keep design/tokens.json, code colors, and shipped assets in sync."""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FAILS: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    print(("PASS " if ok else "FAIL ") + name + (f" — {detail}" if detail else ""))
    if not ok:
        FAILS.append(name)


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def hex6(value: str) -> str:
    return value.lstrip("#").upper()


tokens = json.loads(read("design/tokens.json"))
color = tokens["color"]

required = [
    color["brand"]["primary"]["hex"],
    color["brand"]["accent"]["hex"],
    color["brand"]["dark"]["hex"],
    color["brand"]["white"]["hex"],
    color["ui"]["primaryDark"],
    color["ui"]["primarySoft"],
    color["ui"]["graphite"],
    color["ui"]["muted"],
    color["ui"]["border"],
    color["ui"]["subtle"],
    color["darkMode"]["pageBg"],
    color["darkMode"]["surface"],
    color["darkMode"]["border"],
    color["semantic"]["success"]["fg"],
    color["semantic"]["success"]["bg"],
    color["semantic"]["warning"]["fg"],
    color["semantic"]["warning"]["bg"],
    color["semantic"]["error"]["fg"],
    color["semantic"]["error"]["bg"],
]

control_colors = read("android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Color.kt")
for value in required:
    check(f"control Color.kt has #{hex6(value)}", hex6(value) in control_colors.upper())

check(
    "control Color.kt has darkMode.primarySoft (14% orange)",
    "DarkPrimarySoft = Color(0x24FF8000)" in control_colors,
)

app_theme = read("android/app/src/main/java/com/codingme/wifihid/ui/Theme.kt")
for key in ("primary", "accent", "dark", "white"):
    value = hex6(color["brand"][key]["hex"])
    check(f"app Theme.kt has brand.{key} #{value}", value in app_theme.upper())
for key in ("pageBg", "surface", "border"):
    value = hex6(color["darkMode"][key])
    check(f"app Theme.kt has darkMode.{key} #{value}", value in app_theme.upper())

linux_png = (ROOT / "packaging/linux/wifihid-target.png").read_bytes()
check(
    "Linux icon is a PNG and matches the 512px mark",
    linux_png[:8] == b"\x89PNG\r\n\x1a\n"
    and linux_png == (ROOT / "design/logo/breezekeys-mark.png").read_bytes(),
)

for name, canonical, res in (
    (
        "bridge (orange)",
        "design/android/ic_launcher_foreground.png",
        "android/app/src/main/res/drawable-xxxhdpi/ic_launcher_foreground.png",
    ),
    (
        "control (dark)",
        "design/android/ic_launcher_foreground_control.png",
        "android/control/src/main/res/drawable-xxxhdpi/ic_launcher_foreground.png",
    ),
):
    canonical_bytes = (ROOT / canonical).read_bytes()
    check(f"{name} adaptive foreground is a PNG", canonical_bytes[:8] == b"\x89PNG\r\n\x1a\n")
    check(
        f"{res} matches its canonical foreground",
        (ROOT / res).read_bytes() == canonical_bytes,
    )

canonical_mono = read("design/android/ic_launcher_monochrome.xml")
for res in (
    "android/app/src/main/res/drawable/ic_launcher_monochrome.xml",
    "android/control/src/main/res/drawable/ic_launcher_monochrome.xml",
):
    check(f"{res} matches design/android monochrome canonical", read(res) == canonical_mono)

for res in (
    "android/app/src/main/res/mipmap-anydpi-v26/ic_launcher.xml",
    "android/app/src/main/res/mipmap-anydpi-v26/ic_launcher_round.xml",
    "android/control/src/main/res/mipmap-anydpi-v26/ic_launcher.xml",
    "android/control/src/main/res/mipmap-anydpi-v26/ic_launcher_round.xml",
):
    check(
        f"{res} declares monochrome layer",
        '<monochrome android:drawable="@drawable/ic_launcher_monochrome" />' in read(res),
    )

check(
    "bridge launcher background is #FF8000",
    "#FFFF8000" in read("android/app/src/main/res/values/colors.xml").upper(),
)
check(
    "control launcher background is #1E1E24",
    "#FF1E1E24" in read("android/control/src/main/res/values/colors.xml").upper(),
)

icon_rs = read("sender/src/target/icon.rs")
for value in ("0x1E as f32, 0x1E as f32, 0x24", "0xFF as f32, 0x80 as f32, 0x00", "0x10 as f32, 0xB9 as f32, 0x81"):
    check(f"tray icon.rs palette {value}", value in icon_rs)
check("tray icon uses orange tile", "s * 0.22,\n        ORANGE," in icon_rs)

for font, family in {
    "fredoka_variable.ttf": "Fredoka",
    "plus_jakarta_sans_variable.ttf": "Plus Jakarta Sans",
    "jetbrains_mono_variable.ttf": "JetBrains Mono",
}.items():
    path = ROOT / "android/control/src/main/res/font" / font
    check(f"font {family} present", path.is_file())

for rel in (
    "design/logo/breezekeys-original.jpg",
    "design/logo/breezekeys-logo.png",
    "design/logo/breezekeys-mark.png",
    "design/logo/breezekeys-control-original.jpg",
    "design/logo/breezekeys-control-logo.png",
    "design/logo/breezekeys-control-mark.png",
    "design/android/ic_launcher_foreground.png",
    "design/android/ic_launcher_foreground_control.png",
    "design/android/ic_launcher_monochrome.xml",
    "packaging/linux/wifihid-target.png",
    "docs/assets/launcher-icons-verified.png",
    "design/social-preview.png",
):
    check(f"asset {rel} present", (ROOT / rel).is_file())

if FAILS:
    print(f"\n{len(FAILS)} design token check(s) failed")
    sys.exit(1)
print("\nall design token checks passed")
