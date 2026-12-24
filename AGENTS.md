# AGENTS.md

Guidance for coding agents working in this repository.

## What this is

BreezeKeys (repository `breezekeys`; wire/protocol identifiers remain `wifihid`) is a LAN keyboard/mouse system with four surfaces:

1. **Android bridge app** (`android/app`, Kotlin + Compose + Shizuku UserService)
   that owns two independent `/dev/uhid` devices through a C11 JNI library.
2. **Rust host/sender** (`sender/`, tokio) that authenticates with a 32-byte
   PSK, forwards captured input, and doubles as the desktop **target**:
   `wifihid-target` (tray + pairing QR + Windows `SendInput` / Linux
   `/dev/uinput`) and `wifihid-sender serve` (CLI).
3. **ESP32-C3 firmware** (`esp/`) that acts as a BLE HID host and forwards
   reports over Wi-Fi; its portable core also runs on the host for tests.
4. **Control terminal app** (`android/control`, Kotlin/Compose) that talks to
   the ESP32-C3 over a custom GATT service.

Wire protocol details live in `docs/protocol-v1.md`; phase-by-phase evidence
lives in `docs/verify-phase*.md`. Do not treat comments as a substitute for
those documents.

## Non-negotiable invariants (do not "refactor" these away)

- **No key/mouse data over Binder.** The Shizuku service passes only the PSK/URI
  configuration through AIDL; reports stay inside the native layer.
- **Two independent `/dev/uhid` fds** (keyboard and mouse), independently
  enableable.
- **Release order on every teardown path:** all-zero keyboard report →
  all-zero mouse report → `UHID_DESTROY` → `close(fd)`.
- TCP sockets use `TCP_NODELAY`; the receiver runs a 5 s heartbeat watchdog.
- Authentication is HMAC-SHA256 with a 32-byte PSK; optional transport
  encryption is ChaCha20-Poly1305 with per-connection keys and strict sequence
  numbers (record header as AAD).
- BLE keyboard (re)connection is **one** state machine in
  `esp/src/core/wh_link.c`; `wh_esp_main.c` only performs the scans/opens it
  asks for. Never add a second reconnect loop and never `esp_restart()` from a
  connect/open timeout (a sleeping keyboard must not cause a reboot loop).
- PC-target → ESP host switching is a signed **UDP 37653** intent
  (`wh_switch.c` / `switch_intent.rs`), never a new Wire Protocol frame; the ESP
  applies it only from the active paired host after HMAC/timestamp/rate checks.
- Desktop pointer input is coalesced/smoothed at 125 Hz; keyboard typematic
  repeat is 500 ms delay / 33 ms interval.
- Windows tray/QR code is plain Win32 + GDI (no GUI framework); Linux tray is
  pure-Rust `zbus` StatusNotifierItem + dbusmenu (no GTK/Qt).
- Pairing URIs are `wifihid://host:port/?psk=<64hex>&bus=<virtual|usb>[&enc=1]`.

## Build and test

Windows (PowerShell, from the repository root):

```powershell
cd sender
cargo fmt --all --check
cargo test
cargo build --release
cd ..
.\tools\verify\phase9_win.ps1        # from repo root; 22 checks, needs a desktop session
```

Linux/WSL (root is required for the uinput integration test):

```bash
cd sender && cargo test && cargo build --release
wsl -d Debian -u root -- bash tools/verify/phase9_linux.sh
wsl -d Debian -u root -- bash tools/verify/phase9_linux_desktop.sh
```

Native host tests (Linux, no NDK needed):

```bash
cmake -S native -B native/build -DWIFI_HID_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build native/build -j
ctest --test-dir native/build --output-on-failure
```

Android JVM tests and builds:

```bash
cd android
./gradlew :control:testDebugUnitTest :control:assembleRelease --console=plain
./build-apk.ps1            # Windows helper for app-debug.apk (NDK CMake)
```

Design tokens / asset sync (required after touching colours, icons, or fonts):

```bash
python3 design/tools/check_tokens.py
```

ESP32-C3 firmware (PlatformIO; requires the ESP-IDF toolchain download):

```bash
cd esp
pio run -e esp32c3
pio run -e esp32c3 -t upload --upload-port COM3
python ../tools/esp_serial.py --port COM3 --cmd "status"
```

When the Android user service or its JNI/native code changes, bump
`USER_SERVICE_VERSION` in `android/app/build.gradle.kts` so Shizuku restarts
the old service process.

## Repository rules

- **Never commit secrets or lab identifiers.** This includes PSKs
  (`*.psk`, 64-hex keys), Wi-Fi SSIDs/passwords, device serials, MAC
  addresses, user names in paths, and generated `tools/verify/.runtime/`,
  Gradle/CMake/PlatformIO outputs.
- Use throwaway values in tests (for example
  `000102…1e1f` or random keys generated at runtime).
- Keep generated artifacts out of commits (see `.gitignore`); rebuild them from
  source instead.
- Preserve `.desktop`, SVG, and font files' license notices; see
  `THIRD_PARTY_NOTICES.md`.
- No new third-party dependency without a compatible license and a note
  update.
- Match existing style: Rust 2021 + `cargo fmt`; Kotlin official style; C11
  builds with `-Wall -Wextra -Werror`; Markdown docs in Chinese with English
  identifiers.
- Verify changes with the narrowest relevant test first, then rerun the
  component suite. Do not claim a test/build passed unless you ran it and kept
  the output.
