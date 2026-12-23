# Changelog

All notable changes to this repository are recorded here. The project ships
several separately versioned components (Android apps, Rust host, ESP32-C3
firmware) and release candidates are published as GitHub prereleases; entries
are grouped by date and component version where one exists.

Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [0.9.0-rc.4] - 2026-12-23

ESP32-C3 BLE keyboard auto-recovery release candidate.

### Fixed

- **ESP32-C3 BLE keyboard auto-recovery.** A paired BLE HID keyboard that went to
  sleep (or dropped, left range, or lost its ESP link after a reboot) is now
  reconnected by the firmware itself: one state machine
  (`WH_LINK_IDLE → WAITING → SCANNING → CONNECTING → CONNECTED`) scans for the
  stored bonded identity in short 3 s windows with 2→15 s exponential backoff,
  resetting on success. No control-app involvement is required.
- Removed the 15 s `esp_restart()` from the BLE open path; a sleeping keyboard can
  no longer trigger a reboot loop. A hung open attempt is abandoned after 45 s and
  late results are discarded by ticket.
- Persist the keyboard identity (bonded address, address type, transport, name)
  and the auto-recovery intent in NVS; user disconnect/forget cancels the intent
  (survives reboot), user connect re-arms it.
- Sending all-zero HID reports to the active target on BLE drop so held keys or
  mouse buttons cannot stick, without replaying old reports after reconnect.
- Bridge scan results now retain the paired keyboard even when the 32-entry table
  is full; a control-app scan requested during a background recovery window is
  queued instead of rejected as `busy`.
- New `status` link diagnostics and `get_state` `keyboard.auto_reconnect` /
  `keyboard.reconnect` fields; `tools/esp_reconnect_test.py` logs and summarizes
  scan gaps, identity matches, recovery latency and reboots. See
  [`docs/esp-ble-reconnect.md`](docs/esp-ble-reconnect.md).
- Control-link stability: the recovery countdown is excluded from the structural
  state snapshot (a 1 KB `state` frame was being emitted every 100 ms while the
  keyboard was away), and the GATT TX task stack was raised from 3072 to 5120 B
  after a `wh_gatts_tx` stack-protection panic under that flood.

### Changed

- ESP firmware version string is now `0.9.0`.

### Verified

- ESP32-C3 (COM3) + B.O.W keyboard + control app on farmer-3: 225 host
  assertions, boot/drop auto-recovery without the app (15.1 s and 11.0 s from
  arm/drop to restored input), 10 min of idle scanning with one boot and zero
  crashes, and `bt disconnect` staying off across a reboot. Details and the
  remaining physical-key scenarios: [`docs/verify-ble-reconnect.md`](docs/verify-ble-reconnect.md).

Assets: <https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.4>.

## [0.9.0-rc.3] - 2026-12-23

Control-terminal icon release candidate.

### Changed

- The control terminal now uses the uploaded dark charcoal artwork as its launcher icon (432 px adaptive foreground on #1E1E24, white sloth, orange HB balloon/toggle); the bridge app keeps the orange artwork.
- Added design/logo/breezekeys-control-original.jpg, control PNG exports, design/android/ic_launcher_foreground_control.png, and separate token/asset checks.
- Verified both launcher icons on **farmer-3** (HUAWEI BKL-AL20, Android 10): docs/assets/launcher-icons-verified.png.

Assets: <https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.3>.

## [0.9.0-rc.2] - 2026-12-23

Icon release candidate: uses the uploaded HB artwork directly as the icon source.

### Changed

- Canonical icon source is design/logo/breezekeys-original.jpg; generated 1024/512 PNG exports, 432px padded Android adaptive foreground, 512px Linux desktop icon, and refreshed social preview.
- Removed the vector-redrawn logo/foreground SVGs; Android adaptive icons now use drawable-xxxhdpi/ic_launcher_foreground.png + the monochrome themed-icon layer.
- Added design/tools/make_icons.ps1; -rc tags are now marked as GitHub prereleases automatically.

Assets: <https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.2>.

## [0.9.0-rc.1] - 2026-12-23

First public release candidate (GitHub prerelease), built and published by the
tag/manual Release workflow:
<https://github.com/hb-time/BreezeKeys/releases/tag/v0.9.0-rc.1>.

### Included

- Windows and Linux desktop target + CLI binaries.
- Android bridge app debug APK and control terminal release APK (debug-key signed).
- ESP32-C3 firmware (`firmware.bin`) and `SHA256SUMS`.
- Design asset kit (HB tokens, logo/mark, Android launcher + monochrome layer, Linux icon, social preview).
- CI (Rust Windows/Linux, native CTest, Android tests/APKs, ESP32-C3 firmware) and tag/manual Release workflow.

These are development artifacts; stable-release signing and real-device checks
remaining in the release gate are still pending.

## [Unreleased]

### Added

- Design assets from the provided HB tokens + sloth/HB-balloon artwork: `design/tokens.json` (verbatim), `design/README.md` brand guide, the uploaded artwork as the canonical raster source (`design/logo/breezekeys-original.jpg`) with 1024/512 PNG exports, shared Android adaptive launcher foreground + monochrome themed-icon layer, refreshed notification glyph, Linux desktop icon, and `design/tools/check_tokens.py` CI sync check.
- Android bridge app theme now uses the HB/BreezeKeys palette (light + dark) instead of the old green scheme; both launchers use the orange tile (`#FF8000`).
- Tray icon renderer uses the HB orange tile with white keyboard, charcoal keys and orange/green status dot.
- Repository governance: `LICENSE` (MIT placeholder copyright holder), `THIRD_PARTY_NOTICES.md`, `LICENSES/` texts, `AGENTS.md`, `CONTRIBUTING.md`, `CHANGELOG.md`.
- GitHub Actions CI (Rust formatting/tests/builds on Windows+Linux, native host tests, Android control tests/APKs, ESP32-C3 firmware) and a tag-triggered release workflow with checksums.
- Portable build/test helpers: environment-driven JDK/SDK/Python/ADB detection; Rust toolchain discovery in the Linux verification scripts.

### Changed

- Project and repository renamed to **BreezeKeys** (`breezekeys`). User-facing labels, tray/QR titles, desktop entries, and the virtual input device name use the new brand; compatibility identifiers (`wifihid://`, Android package IDs, `wifihid-*` binaries, state/log paths, BLE `wifihid-ctrl`) are unchanged.
- Icons now use the uploaded HB artwork directly: Android launchers get a 432 px padded adaptive foreground (80% artwork on `#FF8000`), Linux/README/social preview use 512/1024 px PNG exports, the old vector logo/foreground SVGs are removed, and `design/tools/make_icons.ps1` regenerates all raster derivatives.
- The control terminal now uses its own uploaded dark-charcoal artwork (`#1E1E24` background, white sloth, orange HB balloon/toggle); the bridge app keeps the orange variant.

### Security

- Redacted lab credentials from sources and docs: PSK fixtures replaced with a non-secret test vector, Wi-Fi SSID/password replaced with dummy values, MAC/device serial/user paths generalized. Runtime PSKs are generated per run.
- `.gitignore` now excludes generated APKs/firmware images, Python caches, logs, `.env` files, and local verification state.

## 2026-12-23 — Phase 9 desktop target (`sender` 0.4.0)

### Added

- Windows tray executable `wifihid-target.exe`: GUI subsystem, single instance,
  auto-generated/persisted PSK, log file, Win32 tray with status dot, DPI-aware
  GDI pairing-QR window, clipboard copy, `SendInput` injection.
- Linux parity: `dup2` log redirection, abstract UNIX-socket single instance
  with `open-qr`, `SIGTERM`/`SIGINT` graceful shutdown, `zenity`/`kdialog`/
  `xmessage` error dialogs, `--console`.
- Linux desktop packaging under `packaging/linux/`: installer/uninstaller,
  `.desktop` entry, SVG icon, `/dev/uinput` udev rule, autostart and desktop
  shortcut options.
- Verification: `tools/verify/phase9_win.ps1` (22 checks),
  `tools/verify/phase9_linux.sh` (61 unit + 2 integration tests),
  `tools/verify/phase9_linux_desktop.sh` (49 packaging checks).

### Fixed

- Session logging no longer interleaves half lines in the tray executable.
- Tray exit is not blocked by long-lived sessions (per-connection tasks).
- Pairing URI LAN IP avoids VPN/TUN/WSL adapters and is corrected on first
  accepted connection.

## 2026-12-22/23 — Phase 8 control terminal (`control` 0.1.0, firmware 0.8.0)

### Added

- Standalone Compose control app (`com.codingme.wifihid.control`) with
  BLE GATT client, seven screens, demo simulator, and 15 JVM tests.
- ESP32-C3 `wifihid-ctrl` GATT service (`esp/src/ctrl/wh_gatts.c/.h`) with
  fragmentation, notifications, and control commands; verified against the
  app on real hardware.

## 2026-12-22 — Phase 7 ESP32-C3 BLE HID host

### Added

- ESP32-C3 firmware that pairs BLE keyboards/trackpads and forwards reports
  over Wi-Fi to the Android bridge or the Rust desktop target.
- UDP 37652 discovery, up to eight persisted targets, instant `use` switching,
  BLE scan/open console commands, dual UART/USB-Serial-JTAG console support.
- PC target pointer smoothing (125 Hz) and 500 ms/33 ms typematic repeat.

## 2026-12-19…22 — Phases 1–6

### Added

- Phase 1: native `uhid_smoke_test` with two independent `/dev/uhid` devices.
- Phase 2: `uhidcore` TCP daemon with HMAC-SHA256 auth, heartbeat, and release
  ordering (all-zero reports → `UHID_DESTROY` → `close`).
- Phase 3: Compose app + Shizuku UserService; PSK/URI passed once over AIDL,
  input data stays native.
- Phase 4: Rust `wifihid-sender` (URI/PSK auth, ping/type/mouse/test/hold,
  Windows capture, 100 Hz mouse coalescing).
- Phase 5: `/dev/uhid` self-check UX, ROM/startup guidance, port-conflict
  handling, WifiLock/WakeLock and 250 ms keepalive.
- Phase 6: optional ChaCha20-Poly1305 record layer with per-connection keys,
  strict sequence checks, and plaintext-v1 compatibility.

See `docs/verify-phase1.md` … `docs/verify-phase6.md` for the measured
acceptance records.
