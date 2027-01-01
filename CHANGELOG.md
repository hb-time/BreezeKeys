# Changelog

All notable changes to this repository are recorded here. The project ships
several separately versioned components (Android apps, Rust host, ESP32-C3
firmware) and release candidates are published as GitHub prereleases; entries
are grouped by date and component version where one exists.

Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added

- **Layered latency diagnostics (firmware 0.13.5, target 0.6.0).** `get_state`
  now returns a `diag` object with windowed counters (reset on every read):
  BLE mouse arrivals, their max gap and count over 50 ms, forwarded mouse
  reports with their max gap, max step and max send block, and the main-loop
  max period. The target's `~2s` stats line now also prints the mouse arrival
  max gap, gaps over 50 ms and the largest step. Together they show whether a
  stutter comes from the BOW BLE link, the ESP forwarder, or the Wi-Fi/TCP
  path; the counters are temporary and can be dropped once the cause is fixed.
- **Host reorder (`host_swap`, control 0.5.0, firmware 0.10.0).** The host management page
  gains a「主机顺序 · 贴边/分区」list with 上移/下移 buttons. Each tap swaps adjacent slots over
  GATT `host_swap` (`from`/`to`). The ESP swaps host entries, live sessions, auth/error state,
  RTT throttles and replay timestamps, and `active` follows its host, so reordering never
  changes the current injection target; the reply carries a fresh snapshot. Edge, zone and the
  quick-switch panel use the new `index` order; offline hosts keep their slot but are skipped.
  The panel's row layout also supports a 0.35 s long-press drag (swap with the target card),
  using the same `host_swap` command. Verified on hardware: swap 1↔2 moved the active online
  target to slot 2 and back with the live session (and RTT) intact, the order survived
  `device_reboot`, and the App 0.5.0 order list and row drag drove the same swaps.
- **Cursor-zone host switching (target 0.6.0, firmware 0.10.0).** While the cursor is parked
  and ESP input is recent, the Windows target sends 44-byte HMAC'd v2 cursor-position samples
  (UDP 37653) at 10 Hz. The ESP divides the virtual desktop into one equal vertical zone per
  online host (`index` order) and switches only when the cursor sits within ±2 normalized units
  of an adjacent seam for 350 ms, with a 600 ms cooldown — a normal crossing never switches.
  Offline hosts are skipped, N<2 disables zones, the tray toggle covers both edge and zone
  switching, and the sender is identified by source IP + PSK (two slots may share one IP).
  Verified on hardware: park at x=1445 (2 hosts, seam 50%) → `[zone] ... seam 2/2` → host [3],
  reverse sample `pos=127` → host [1]; `accepted=4 (zone=4, samples=25) rejected=0`.
- **PC target 0.6.0 — runtime edge-switch toggle.** The Windows tray menu now has a
  「贴边切换：鼠标到屏幕边缘」 check item that enables/disables screen-edge switching
  immediately, without restarting the target. `--no-edge-switch` sets the initial state to
  off; the tray can still turn it back on. The cursor watcher keeps feeding its latch while
  disabled, so re-enabling cannot fire a stale trigger. Script/test hook: post
  `WM_APP_TOGGLE_EDGE` (`WM_APP+6`) to the `WifiHidTargetWnd` tray window.
- **ESP32-C3 firmware 0.10.0 — production OTA.** A/B partition table
  (`ota_0`/`ota_1`, 1.75 MB each, otadata), bootloader rollback, HTTPS manifest
  download with CA-bundle TLS, detached Ed25519 signature verification, streamed
  `esp_ota_write` with SHA-256/length/chip checks, `READY → REBOOTING →
  SELF_TEST → SUCCESS` state machine, local health check before
  `esp_ota_mark_app_valid_cancel_rollback()`, and automatic bootloader rollback
  on a failed self-test. NVS (Wi-Fi, keyboard bond, host table + PSK) is kept.
- Control GATT commands `ota_check` / `ota_start` / `ota_cancel` / `ota_status`
  plus an `ota_status` event with real bytes/percent; downgrades are rejected
  from GATT and only the serial console `ota force` can authorise one.
- Android control terminal firmware page: current version/partition, manifest
  URL, check/confirm/cancel, real progress, persisted success/failure/rollback
  result; demo mode simulates all four outcomes.
- OTA tooling: `tools/ota/build_manifest.py` (Ed25519 detached signature),
  `check_layout.py`, `make_usb_package.py` (individual-offset migration that
  preserves `0x9000` NVS), `ci_artifacts.py`, and the manual
  `.github/workflows/ota.yml` signing workflow (no release is published).
- Docs: [`docs/ota.md`](docs/ota.md) — partitions, state machine, manifest,
  security, migration, recovery and the PASS/FAIL/BLOCKED test matrix; release
  guide updated.
- **Control-terminal remote text input (`text_input`, v1; control 0.3.0).** A new GATT command
  types ASCII chunks through the ESP into the active host as boot HID reports:
  128-byte chunks, 20 ms key hold, 4–100 ms inter-key gap, `text_stop`, and
  `text_status` progress events. The portability core `esp/src/core/wh_text.c`
  owns validation/mapping/timing and is covered by host tests; the app adds a
  "远程文字输入" card on the keyboard page with capability detection, ASCII
  validation, chunked flow control and abort. The ESP aborts and releases keys
  host switch/disconnect, control-link loss and OTA; text is never logged.
  Protocol: [`docs/control-text-input.md`](docs/control-text-input.md).
- **Chinese/Unicode text input (control 0.4.0, target 0.6.0).** `text_input` now accepts
  UTF-8 BMP text (Chinese and full-width punctuation) up to 128 code points / 384 bytes.
  ASCII still uses HID key codes; non-ASCII uses the V1 reserved byte as a Unicode marker
  (`KBD_REPORT` byte1=0x02 + UTF-16LE code unit) and the Windows target injects it with
  `SendInput(KEYEVENTF_UNICODE)`, independent of the host IME. The App validates and
  chunks by code points and exposes the `unicode` capability; the ESP rejects invalid
  UTF-8 and non-BMP characters. Verified on hardware: `你好BreezeKeys中文测试` arrived
  byte-for-byte in Notepad. Old targets and the Linux target remain ASCII-only for this
  feature.
- Verified the text pipeline on a real ESP32-C3 (COM3) with farmer-3 running
  control 0.3.0: capability discovery, `Hello\nBreeze`, a 203-character
  two-chunk send and a mid-flight stop (18/128 chars, stable afterwards) all
  matched the host Notepad byte-for-byte. The 8 ms key hold occasionally lost
  Shift on the first uppercase letter after Enter on Windows; the final
  protocol holds each key for 20 ms and the Windows target sends modifier key
  downs in a separate `SendInput` before the letter. No-host and mid-typing
  host-switch cases still need a stable test window (the ESP auto-reconnects
  the active host) and stay marked BLOCKED in the matrix.

- **Control terminal 0.2.0 — landscape quick-switch panel.** Two modes over the
  ESP host table: a one-machine-per-page pager (swipe left/right) and a
  left-to-right layout of all paired machines. Cards show slot, name,
  `host:port`, online/offline/auth-failed state, encryption and RTT; switching
  calls the existing `use` command. The panel opens in forced landscape and
  returns to portrait on exit without recreating the BLE control link.
- The chosen mode persists in `SharedPreferences` (`quick_switch/mode`).
- Footer **上一台 / 下一台** chips switch to the active host's left/right
  neighbour via `quickSwitchNeighbor` (disabled at the ends), so the same
  adjacent-host definition already drives a one-tap switch and will drive the
  future edge gesture.
- `quickSwitchHosts` / `quickSwitchInitialPage` / `quickSwitchNeighbor` in
  `model/QuickSwitch.kt` define the host order and left/right neighbours for the
  planned "mouse at the screen edge -> switch" feature.
- Demo mode seeds Studio-PC / Office-PC / Media-PC so the panel can be shown
  without an ESP32-C3.
- Tests: `QuickSwitchLayoutTest` (6 cases); control unit tests 21/21;
  `:control:assembleRelease` succeeds. Details:
  [`docs/control-quick-switch.md`](docs/control-quick-switch.md).
- Verified on **farmer-3** (Android 10 / EMUI 10): landscape open, both layouts,
  in-card switch changes the active host (`活动 02 / 3`), back restores portrait
  without recreating the BLE link. Screenshots:
  `docs/assets/control-quick-switch-row.png`, `...-slide.png`.
- **PC target → ESP host switching (edge intent), target 0.5.0.** Windows detects
  the cursor at the virtual-desktop left/right edge and sends a 44-byte
  HMAC-SHA256-signed UDP datagram (port 37653); the ESP accepts it only from the
  active paired host, checks the timestamp/rate, releases held keys and switches
  to the nearest online neighbour. Tray menu items (`切换到上一台/下一台`) on
  Windows and Linux; `--no-edge-switch` disables the watcher. No Wire Protocol
  change, so old phones/ESP builds are unaffected. Details:
  [`docs/target-to-esp.md`](docs/target-to-esp.md).
- Verified PC→ESP on a real ESP32-C3 (firmware 0.10.0, COM3): a right-edge cursor
  after ESP mouse input produced `[edge] PC target ... requested next -> active host
  [2]`, `active host` moved from `[1]` to `[2]`, and the counter read
  `accepted=1 rejected=0`. A wrong PSK, a replayed datagram and a within-300 ms
  extra intent were all rejected (`rejected=3`); the left edge produced a valid
  `previous` intent with no online neighbour before `[1]`, so it stayed put.

### Fixed

- **Host session handling without blocking input (firmware 0.13.7, build
  `0.13.8+reconn`).** The active host's auto-reconnect ran `wh_session_connect()`
  (up to 3 s per poll step) synchronously from the 1 ms input loop, so whenever
  the active host was asleep or offline `loop_gap_max_ms` read ~3020–3030 ms
  every window (and ~3014 ms on the first connect after boot) while the BLE HID
  queue backed up. The blocking handshake now runs in a `host_conn` worker task
  (`session_connect_request`/`host_connect_poll`) and the GATT `host_connect`
  command no longer blocks the loop either; a finished result is applied only if
  the slot was not closed/swapped/deleted in the meantime. Steady-state frame
  sends now use a 200 ms deadline instead of the 3 s handshake timeout, so one
  stuck host can no longer freeze forwarding for seconds per report. A session
  that stops answering PINGs is closed after 5 s (mirrors the receiver's
  heartbeat watchdog) instead of waiting for TCP to give up on a half-open
  socket. The connect worker uses a 4 KB stack (0.13.8) so the extra task costs
  4 KB of heap; the 0.13.7 test build with a 6 KB stack lowered post-boot
  `free_heap` from ~37.8 KB to ~30 KB and let ordinary BLE/GATT bursts dip
  `min_free_heap` to 5–7 KB.
- **OTA failure reason survives a reboot (firmware 0.13.7).** `boot_reconcile()`
  restored the persisted OTA record's target/previous/channel/url/state but not
  its `error_code`/`error_message`, then saved the empty fields back to NVS.
  A failed update therefore always came back as `FAILED` with no error after
  any reboot (the App showed "unknown reason"), which is also why the first
  failed 0.13.4 → 0.13.5 GATT start lost its `check_failed` message. Both
  strings are now restored together with the rest of the record, so the
  original failure code and message are reported after the restart.
- **ESP32-C3 BLE input scheduling (firmware 0.13.6, build `0.13.6+hidhprio`).**
  The HID host event task (`esp_hidh_events`) is created by `esp_hidh_init()`
  at the caller's priority, i.e. `app_main`'s priority 1, and its event queue
  is only 5 deep with blocking `portMAX_DELAY` posts from the GATTC callback.
  On the single-core C3, Wi-Fi and the BT controller run at 23 and lwIP at 18,
  so under input traffic the event task was starved: the callback saw 100–478 ms
  gaps while the BOW direct on Windows was smooth, the 5-slot queue filled and
  blocked the Bluedroid callback, and events arrived at the forwarder in
  bursts (with `loop_gap` 8–14 ms and `tx_block` 2–3 ms, so the forwarder
  itself was not the bottleneck). Raise the HID event task to priority 12 and
  the main forwarding loop from 1 to 5, keeping both below lwIP and Wi-Fi.
- **ESP32-C3 Wi-Fi/BLE coexistence (firmware 0.13.2, build `0.13.2+coex`).** On
  the single-radio C3 the BLE side (BOW HID host link plus the control-terminal
  advertisement/connection) competes with 2.4 GHz Wi-Fi forwarding. The
  control-service advertisement is now 100–120 ms (was 40–60 ms) and
  `esp_coex_preference_set(ESP_COEX_PREFER_WIFI)` is applied at BLE init. The
  BOW connection interval stays at the original 7.5–15 ms: the 0.13.1+ble-tune
  build tried 15–30 ms, the real BOW touchpad then felt visibly sticky and
  jumped, and the slower interval produced no measurable win, so it was
  reverted.
  Deployed over the air to the real device (0.13.0 → 0.13.1, OTA `SUCCESS`);
  a passive BLE scan measured 109–141 ms advertisement gaps, matching the new
  setting (the old firmware advertised every 40–60 ms). Idle ICMP runs
  (150 samples at 100 ms, PC on 5 GHz) improved from p50 75 ms / 102 spikes
  over 40 ms on the congested channel 11 to p50 9 ms / 54 spikes after moving
  the AP to channel 6. With the BOW connected the target received the touchpad
  reports and a parallel ping run lost no packets, but one earlier BOW +
  control-terminal run dropped the ESP from Wi-Fi (BLE and GATT still answered,
  a reboot recovered it) and did not reproduce in two later runs; that remains
  under observation.
- **Pointer motion latency (host target).** The 125 Hz smoothing pump now applies 80%
  of the remaining delta per 8 ms tick instead of 55%, cutting the cursor's
  follow-up tail from roughly 30 ms to 15 ms while keeping the smoothing. On
  Windows the target raises the system timer to 1 ms for the session so Condvar
  timeouts are not rounded to the default 15.6 ms tick. Instrumented runs show
  127–130 pump steps per 2 s on the real target. (ESP 2.4 GHz Wi-Fi / BLE
  coexistence still dominates end-to-end latency and is not addressed here.)
- **Linux Unicode text ordering (host target).** Non-ASCII BMP text is now coalesced
  into segments (130 ms after the last code unit, or 256 bytes) and typed on a
  dedicated worker so subprocess/clipboard I/O never blocks the session. Normal
  keys, mouse buttons/wheel, and keyboard-disable/session-end paths wait for the
  segment (bounded by 1 s), so `中文abc` stays in order and buffered text cannot
  land in a window focused after a click. A hung desktop helper is killed after
  5 s instead of blocking `Drop`. Verified by the WSL `phase9_linux.sh` suite
  (86 lib + 2 CLI unit tests, SNI/dbusmenu/QR integration and evdev loopback).
- **Target session takeover (host target).** The active-session id only moves
  upward, so an older concurrent `AUTH_OK` cannot evict a newer controller; a
  superseded or failed-auth session no longer overwrites the live session's
  tray status.
- **Pairing URI logging (host target).** Tray/`serve` logs now print the endpoint
  plus the masked PSK fingerprint; the key-bearing `wifihid://…psk=…` URI is only
  printed when stdout is an interactive terminal (or explicitly with
  `wifihid-target --console`). Open-QR/copy actions no longer write it either.
- **Android BLE teardown.** `RealBleTransport.dispose()` now tolerates the
  dispatcher closing between a callback's `post` check and its `launch`, so a
  late GATT/scan callback cannot raise `RejectedExecutionException`.
- **ESP32-C3 input and persistence.** The active host is stored in its own NVS
  `u8` key (with legacy `hosts`-blob fallback), BLE mouse deltas are coalesced
  with overflow checks before forwarding, Wi-Fi SSID snapshots use a cache,
  the `"` mapping is `0x34 + LSHIFT`, and `send_all()` only polls after `EAGAIN`.
- **OTA signature buffer.** The signature is read into `SIG_MAX + 1` bytes so a
  maximum-length response is NUL-terminated without an out-of-bounds write.
- **Host-switch latency (firmware 0.13.0, target 0.6.0).** Edge/tray/app switches
  used to write the ~700 B host blob to NVS synchronously from the 1 ms input
  loop, so BLE reports queued behind the flash write and arrived in bursts.
  Switches now only mark the active-host index dirty and the loop commits the
  single `active` `u8` once 1.5 s pass without another switch (or right before an
  explicit reboot); a power cut loses at most that window. On Windows the cursor
  watcher also samples every 16 ms (was 40), re-arms after 8 inward pixels (was
  24) and cools down 250 ms (was 800); the ESP already rate-limits v1 intents at
  300 ms, so the old cooldown only added latency and made repeated edge swipes
  feel stuck.
- **OTA first-boot reconciliation (firmware 0.13.0).** A successful signed update
  could be reported as `FAILED / reboot_interrupted` in the App: on the first
  boot of the new image the persisted `REBOOTING` record was classified before
  `pending_verify`, so a normal first boot looked like an interrupted reboot.
  The reconciler now enters `SELF_TEST` whenever the running image is the target
  and still pending, and reports `SUCCESS` when the target image booted with the
  bootloader no longer pending; a genuine `REBOOTING` record on the old image
  still reports `reboot_interrupted`. Verified by a real OTA (0.11.0 → 0.12.0):
  the new image ran its health task, reported `pending_verify=false`, and the
  state ended as `SUCCESS`.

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
- `packaging/linux/build-deb.sh` + `packaging/linux/deb/` build an installable Debian package (`dist/breezekeys-target_<version>_<arch>.deb`): `/usr/bin/wifihid-target`, an application-menu launcher, the hicolor icon, the `/dev/uinput` udev rule as a conffile, and `postinst`/`postrm` that load `uinput`, reload udev and add the invoking `SUDO_USER`/`PKEXEC_UID` to the `input` group.
- `--version v0.9.0-rc.3` is normalized to the Debian version `0.9.0~rc.3`; the Release workflow publishes `breezekeys-target_*_amd64.deb` and CI builds it as a packaging smoke test.
- `wifihid-target --no-inject` / `wifihid-sender serve --no-inject`: validate and count reports without touching `/dev/uinput` or `SendInput`, for packaging tests, CI and protocol diagnosis.
- `tools/verify/phase9_linux_desktop.sh` now builds and inspects the `.deb` (control fields, conffiles, payload modes, packaged `--help`, non-root `postinst`) and runs the target with `--no-inject` when `/dev/uinput` is not writable: 94 PASS / 0 FAIL.
- Linux tray icon is now the brand artwork (`design/logo/breezekeys-mark.png`) with the waiting/connected badge, rendered at 16/22/24/32/48/64 px as `IconPixmap`; `wifihid-target --dump-icons <hicolor>` writes matching `hicolor` theme icons (`breezekeys-target`, `breezekeys-target-connected`) so `IconName` is used when installed.
- The tray menu gained 「打开状态/日志」 (opens the target log or state dir) next to the status row, 「显示配对二维码」, 「复制配对 URI」 and 「退出」.
- `wifihid-target --instance <name>` runs an isolated single-instance namespace (tests/debug next to a running tray), and `--dump-icons` is used by `install.sh`/`build-deb.sh` so panel art and launcher cannot drift.
- Linux tray/install verification now exercises the real SNI + DBusMenu contract (menu object path, `AboutToShow` boolean, 6 pixmap sizes, theme icons) and runs the uinput loopback when the user is in the `input` group (no root required).

### Fixed

- **Menu status row never refreshed**: `LayoutUpdated` only re-reads the layout in GNOME's AppIndicator client (`_requestProperties` is called for *new* items only), so the row kept its first label (`已连接` stayed `等待连接`). The tray now emits the dbusmenu `ItemsPropertiesUpdated` signal with the status item's new label/properties whenever the text changes.
- **Idle wording**: after pairing, an idle target said 「等待配对」, which read as "pairing was lost". It now says 「已配对 · 等待连接」 (or 「等待连接」 before any pairing) on the tray title, tooltip and menu row, driven by a `paired` flag set from a reused/PSK-supplied key or a successful authentication.
- **No right-click menu on GNOME**: `Menu` was exported as a string (`s`) instead of the object path (`o`) that the StatusNotifierItem interface declares, so GNOME's AppIndicator extension dropped the value (`Received property Menu with type s does not match expected type o`) and never created the DBusMenu client. It is now exported as `o` (`/MenuBar`).
- **Generic/placeholder tray icon**: the item reported `Status=Passive` while waiting for a pairing; GNOME's AppIndicator extension hides the button and skips icon updates for passive items. Status is now `Active`; the state is shown by the dot, the tooltip and the menu's status row.
- `AboutToShow` returned an empty array (`ai`); the dbusmenu spec (and GNOME's client) expect a boolean (`b`). It now replies `true`.
- The SNI `NewStatus` signal was emitted with a string argument; the spec takes none.
- Linux target fails fast when `/dev/uinput` is not writable instead of authenticating a controller and dropping it immediately (a missing udev rule / `input` group membership used to surface only as `connection closed by host during handshake`).
- The startup probe only checks that `/dev/uinput` opens write-only, so every launch no longer registers and destroys a ghost keyboard/mouse in the input tree.
- ESP32-C3 controller core now reports a host EOF after `AUTH_OK` as `connection closed by host after authentication` (host input backend problem), keeping `connection closed by host during handshake` for genuine pre-auth failures.
- Added the `/dev/uinput` udev/`usermod` fix commands to the startup error, the installer docs and `docs/verify-phase9.md`.
- Linux target no longer pops a `zenity` error dialog for command-line errors typed in a terminal (`isatty(2)` check); GUI launches still get the dialog.
- A missing session bus / StatusNotifierWatcher no longer kills the target: the tray failure is a warning and the target keeps serving. The fallback **does not write the pairing URI/PSK into the log**: without a tray it logs only the endpoint + a hint, and prints the URI and terminal QR only with `--console` (existing startup/QR-action URI logging is unchanged and still noted in docs/verify-phase9.md §9).
- Linux and Windows tooltips are split (`linux_tooltip()` vs the unchanged `tooltip()`), so the「已配对 · 等待连接」wording stays Linux-only and the Windows tray text is untouched.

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
