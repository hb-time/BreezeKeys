# Release Guide

This document describes how BreezeKeys turns a validated commit into published
artifacts. It intentionally separates **CI** (verification) from **Release**
(publication).

Remote: **<https://github.com/hb-time/BreezeKeys>** (`git@github.com:hb-time/BreezeKeys.git`).

Current release: **v0.9.0-rc.4** (prerelease, 2026-12-23) —
<https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.4>. It is a
development preview: APKs are debug-signed, desktop binaries are unsigned, and
the release body says so. The release gate below still applies to a stable
release.

## Versioning today

The project has no unified release version yet; it ships independent component
versions:

| Component | Current version | Source |
|---|---|---|
| Android bridge app | 0.6.1 (`USER_SERVICE_VERSION=6`) | `android/app/build.gradle.kts` |
| Android control terminal | 0.2.0 | `android/control/build.gradle.kts` |
| Rust host / desktop target | 0.5.0 | `sender/Cargo.toml` |
| ESP32-C3 firmware | 0.10.0 (A/B OTA + Ed25519 manifest) | `esp/platformio.ini` |
| Repository / product brand | BreezeKeys | `README.md`, `LICENSE` |

For the first public release, use a single project tag (for example
`v0.9.0-rc.4` for a release candidate, then `v1.0.0`), while keeping the
component versions above in release notes. Do not tag until the release gate
below is satisfied; tags are what trigger `.github/workflows/release.yml`.

## What CI publishes

`.github/workflows/ci.yml` runs on `main`/PR/manual dispatch and uploads
**Actions artifacts only** (no GitHub Release):

| Artifact | Contents |
|---|---|
| `android-apks` | `app-debug.apk`, `control-release.apk` |
| `esp32c3-firmware` | `firmware.bin`, `dist/ota/breezekeys-firmware-<ver>-app.bin`, signed CI manifest (`manifest.json`/`.sig`/`.pub`; ephemeral key, not for devices), USB migration package (`usb-migration-<ver>/`) |

The Rust and native jobs build/test but do not upload artifacts. The Linux Rust
leg additionally runs `packaging/linux/build-deb.sh --no-build` as a packaging
smoke test (the `.deb` itself is only published by the Release workflow).

## What the Release workflow publishes

`.github/workflows/release.yml` runs on `v*` tag push, or on manual dispatch
with a non-empty `tag` input. It builds on fresh runners and publishes a
GitHub Release containing:

| File | Contents |
|---|---|
| `breezekeys-target-linux-x86_64` | Linux tray target |
| `breezekeys-sender-linux-x86_64` | Linux CLI / `serve` |
| `breezekeys-target_<version>_amd64.deb` | Debian/Ubuntu package: `/usr/bin/wifihid-target`, app-menu launcher, hicolor icon, `/dev/uinput` udev rule + conffile, `postinst` (udev reload + `input` group); `sudo apt install ./…` |
| `breezekeys-target-windows-x86_64.exe` | Windows tray target |
| `breezekeys-sender-windows-x86_64.exe` | Windows CLI / `serve` |
| `breezekeys-app-debug.apk` | Android bridge app (debug build) |
| `breezekeys-control-release.apk` | Android control terminal (release build, debug-key signed) |
| `breezekeys-firmware-esp32c3.bin` | ESP32-C3 app-only firmware (also the OTA image) |
| `breezekeys-firmware-<ver>-usb-migration.zip` | First-time USB migration package for old factory-only devices (bootloader + table + otadata + app; preserves NVS) — attach only for migration |
| `SHA256SUMS` | SHA-256 checksums for every file above |

GitHub additionally attaches auto-generated source archives and release notes.
Manual dispatch with an empty `tag` only builds Actions artifacts and does not
publish a Release. `prerelease` can be set for manual runs.

**Not included in the automatic release:** automatic/unattended OTA rollout,
merged 0x0 ESP flash images, and any OTA manifest signed with an ephemeral key.
OTA packages are produced manually by `.github/workflows/ota.yml` with the
release key and are attached after the gate; see [`docs/ota.md`](ota.md) for
manifest, signature, migration and rollback rules. Signed APKs, Windows
installers/MSI and AppImage also require additional signing or
packaging work.

## Build a local bundle (no publishing)

`tools/release/bundle.py` stages already-built artifacts into
`dist/<version>/` with canonical names, `release-notes.md`, and
`SHA256SUMS`. It mirrors the Release workflow payload and is useful for smoke
checks before tagging.

```bash
# 1) Build everything once (or reuse existing artifacts)
cd sender && cargo build --release && cd ..
cd android && ./gradlew :app:assembleDebug :control:assembleRelease --console=plain && cd ..
cd esp && pio run -e esp32c3 && cd ..

# 2) Windows: also collect the Linux binaries from WSL, then bundle both
mkdir -p tools/verify/.runtime/linux-bin
wsl -d Debian -u root -- bash -lc \
  'cp ~/wifihid-target/release/wifihid-target ~/wifihid-target/release/wifihid-sender \
      /mnt/d/Project/CodingMe/breezekeys/tools/verify/.runtime/linux-bin/'
python tools/release/bundle.py --version v0.9.0-rc.4 \
  --linux-dir tools/verify/.runtime/linux-bin

# Linux host: the native binaries are picked up automatically
python3 tools/release/bundle.py --version v0.9.0-rc.4

# Verify the checksums
cd dist/v0.9.0-rc.4 && sha256sum -c SHA256SUMS
```

The script refuses to run if an expected artifact is missing; `--build` can
run the Rust, Android, and firmware builds first. Local bundles are written to
`dist/` (git-ignored) and are not pushed anywhere.

## Release gate

Before creating a public tag:

- [ ] CI green on the commit to release (`.github/workflows/ci.yml`)
- [ ] Windows (`phase9_win.ps1`, 22 checks) and Linux
      (`phase9_linux.sh`, `phase9_linux_desktop.sh`) rerun on that commit
- [ ] Real GNOME/KDE menu/tray check, BOW S2→S3 attach, phone camera scan
- [ ] Android release keystore configured; decide whether APKs stay
      debug-signed development artifacts
- [ ] `LICENSE` copyright holder filled in; third-party notices reviewed
- [ ] BreezeKeys name/trademark/domain checked
- [ ] No secrets/lab identifiers in the tree (`git grep`/secret scanner)
- [ ] `git status` clean and `CHANGELOG.md` updated
- [ ] Tag + push; confirm the Release workflow produced all files and
      `SHA256SUMS`

## Manual publish

```bash
# Automatic: push a tag
git tag v0.9.0-rc.4
git push origin v0.9.0-rc.4

# Or from GitHub UI: Actions → BreezeKeys Release → Run workflow,
# fill `tag` (e.g. v0.9.0-rc.4) and optional prerelease flag.
```

The publish job creates the tag at the workflow commit when triggered manually.
Only tag pushes are immutable release points; manual publishing is for
development/preview artifacts.
