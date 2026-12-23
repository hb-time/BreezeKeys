#!/usr/bin/env python3
"""Assemble a local BreezeKeys release bundle (mirrors release.yml payload).

This helper packages already-built artifacts from this checkout; it does not
publish anything. Use --build to run the Rust/Android/firmware builds first,
then pass --linux-dir with a directory containing the Linux `wifihid-target`
and `wifihid-sender` binaries when you want one bundle to contain both desktop
platforms (the GitHub workflow builds them on separate runners).
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXE = ".exe" if os.name == "nt" else ""


def run(cmd: list[str], cwd: Path) -> None:
    print("+", " ".join(cmd), f"(cwd={cwd})")
    subprocess.run(cmd, cwd=cwd, check=True)


def read_version(path: Path, pattern: str) -> str:
    text = path.read_text(encoding="utf-8")
    match = re.search(pattern, text, re.MULTILINE)
    return match.group(1) if match else "unknown"


def component_versions() -> dict[str, str]:
    return {
        "android_bridge": read_version(
            ROOT / "android/app/build.gradle.kts", r'versionName\s*=\s*"([^"]+)"'
        ),
        "android_control": read_version(
            ROOT / "android/control/build.gradle.kts", r'versionName\s*=\s*"([^"]+)"'
        ),
        "rust_host": read_version(ROOT / "sender/Cargo.toml", r'^version\s*=\s*"([^"]+)"'),
        "esp32c3_firmware": read_version(
            ROOT / "esp/platformio.ini", r'CONFIG_WH_FW_VERSION=\\"([^"\\]+)\\"'
        ),
    }


def git_short() -> str:
    try:
        out = subprocess.run(
            ["git", "rev-parse", "--short", "HEAD"],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        return out.stdout.strip()
    except Exception:
        return "unknown"


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def copy_artifact(src: Path, out_dir: Path, name: str, files: list[Path]) -> None:
    if not src.is_file():
        raise SystemExit(f"missing artifact: {src}\nbuild it first or pass --build")
    dst = out_dir / name
    shutil.copy2(src, dst)
    files.append(dst)
    print(f"[stage] {src} -> {dst.name} ({dst.stat().st_size} B)")


def maybe_build(args: argparse.Namespace) -> None:
    if not args.build:
        return
    run(["cargo", "build", "--release"], ROOT / "sender")

    if os.name == "nt":
        gradlew = ROOT / "android/gradlew.bat"
    else:
        gradlew = ROOT / "android/gradlew"
    run(
        [str(gradlew), ":app:assembleDebug", ":control:assembleRelease", "--console=plain"],
        ROOT / "android",
    )

    pio = os.environ.get("PIO", "pio")
    run([pio, "run", "-e", "esp32c3"], ROOT / "esp")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--version",
        default="",
        help="release label used in the directory name (default: local-<git sha>)",
    )
    parser.add_argument(
        "--out",
        default="",
        help="output directory (default: dist/<version>)",
    )
    parser.add_argument(
        "--linux-dir",
        default="",
        help="directory with Linux wifihid-target/wifihid-sender binaries to include",
    )
    parser.add_argument("--build", action="store_true", help="run Rust/Android/firmware builds")
    args = parser.parse_args()

    version = args.version or f"local-{git_short()}"
    out_dir = Path(args.out) if args.out else ROOT / "dist" / version
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    maybe_build(args)

    plat = "windows" if os.name == "nt" else "linux"
    files: list[Path] = []

    for tool in ("target", "sender"):
        copy_artifact(
            ROOT / f"sender/target/release/wifihid-{tool}{EXE}",
            out_dir,
            f"breezekeys-{tool}-{plat}-x86_64{EXE}",
            files,
        )

    if os.name == "nt" and args.linux_dir:
        linux_dir = Path(args.linux_dir)
        for tool in ("target", "sender"):
            copy_artifact(
                linux_dir / f"wifihid-{tool}",
                out_dir,
                f"breezekeys-{tool}-linux-x86_64",
                files,
            )

    copy_artifact(
        ROOT / "android/app/build/outputs/apk/debug/app-debug.apk",
        out_dir,
        "breezekeys-app-debug.apk",
        files,
    )
    copy_artifact(
        ROOT / "android/control/build/outputs/apk/release/control-release.apk",
        out_dir,
        "breezekeys-control-release.apk",
        files,
    )
    copy_artifact(
        ROOT / "esp/.pio/build/esp32c3/firmware.bin",
        out_dir,
        "breezekeys-firmware-esp32c3.bin",
        files,
    )

    versions = component_versions()
    commit = git_short()
    now = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")

    notes = out_dir / "release-notes.md"
    notes.write_text(
        "\n".join(
            [
                f"# BreezeKeys {version}",
                "",
                f"- Commit: `{commit}`",
                f"- Assembled: {now}",
                f"- Host: {platform.platform()}",
                "",
                "## Components",
                "",
                f"- Android bridge app: {versions['android_bridge']}",
                f"- Android control terminal: {versions['android_control']}",
                f"- Rust host / desktop target: {versions['rust_host']}",
                f"- ESP32-C3 firmware: {versions['esp32c3_firmware']}",
                "",
                "## Notes",
                "",
                "- Development bundle, not a production-signed release.",
                "- The Android bridge APK is a debug build.",
                "- The Android control APK is a release build but currently signed with the debug key.",
                "- Desktop binaries are unsigned.",
                "- No installer packages are included.",
                "- Verify SHA256SUMS before installing or flashing.",
            ]
        )
        + "\n",
        encoding="utf-8",
    )
    files.append(notes)

    sums = out_dir / "SHA256SUMS"
    sums.write_text(
        "".join(f"{sha256(path)}  {path.name}\n" for path in sorted(files)),
        encoding="utf-8",
    )
    print(f"\n[ok] {len(files)} files + SHA256SUMS in {out_dir}")
    print((sums).read_text(encoding="utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
