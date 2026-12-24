# Third-Party Notices

This repository's original code and documentation are licensed under the MIT
License (see `LICENSE`). The components below are third-party works used by,
or required to build, the project. Their licenses are compatible with the MIT
License; the full license texts are in `LICENSES/`.

No third-party binaries (APKs, firmware images, Gradle caches, vendor SDKs)
are committed to this repository. Builds download them from their upstream
sources; check the upstream terms before redistributing a built artifact.

## ESP32-C3 firmware

| Component | Version / location | License |
|---|---|---|
| `esp/src/bt/esp_hid_gap.c`, `esp/src/bt/esp_hid_gap.h` (adapted from the ESP-IDF `esp_hid_host` example) | ESP-IDF 5.4 era, Copyright 2021-2024 Espressif Systems (Shanghai) CO LTD | `Unlicense OR CC0-1.0` (SPDX headers in the files); texts: `LICENSES/Unlicense.txt`, `LICENSES/CC0-1.0.txt` |
| ESP-IDF framework, `esp_hid` component, RISC-V toolchain | downloaded by PlatformIO (`platform = espressif32@6.10.0`, `framework = espidf`) | Apache-2.0 / other upstream terms (not vendored here) |
| `esp/src/core/wh_ed25519.c` (trimmed TweetNaCl: SHA-512 + Ed25519 verify) | TweetNaCl 20140427 (Daniel J. Bernstein et al.) | Public domain (<https://tweetnacl.cr.yp.to/>); attribution retained in the file header |

## Android apps

| Component | Version | License |
|---|---|---|
| AndroidX Core, Lifecycle, Activity Compose, Compose UI/Material3, Navigation Compose, CameraX, Material Icons Extended | see `android/gradle/libs.versions.toml` | Apache-2.0 |
| Kotlin standard library, Kotlin Compose compiler plugin | 2.0.21 | Apache-2.0 |
| Shizuku `api` / `provider` (`dev.rikka.shizuku`) | 13.1.5 | Apache-2.0 |
| ZXing core (`com.google.zxing:core`) | 3.5.3 | Apache-2.0 |
| Gradle wrapper (`android/gradle/wrapper/gradle-wrapper.jar`) and Gradle distribution | 8.9 | Apache-2.0 |
| Android Gradle Plugin | 8.7.3 | Apache-2.0 |
| JUnit 4 | 4.13.2 (unit tests only, not shipped) | Eclipse Public License 1.0 |
| `org.json:json` | 20240303 (unit tests only, not shipped) | JSON License (test-only; review before redistributing test artifacts) |

Bundled fonts (`android/control/src/main/res/font/`):

| Font file | Copyright | License text |
|---|---|---|
| `fredoka_variable.ttf` | Copyright 2016 The Fredoka Project Authors | `LICENSES/fonts/Fredoka-OFL.txt` (SIL OFL 1.1) |
| `jetbrains_mono_variable.ttf` | Copyright 2020 The JetBrains Mono Project Authors | `LICENSES/fonts/JetBrainsMono-OFL.txt` (SIL OFL 1.1) |
| `plus_jakarta_sans_variable.ttf` | Copyright 2020 The Plus Jakarta Sans Project Authors | `LICENSES/fonts/PlusJakartaSans-OFL.txt` (SIL OFL 1.1) |

The OFL permits bundling these fonts with the application, provided the
copyright notices and license texts are retained.

## Rust crates (`sender/Cargo.lock`)

Direct dependencies declared in `sender/Cargo.toml`:

| Crate | License (upstream) |
|---|---|
| `anyhow`, `chacha20poly1305`, `clap`, `hmac`, `sha2`, `getrandom`, `qrcode`, `png`, `windows-sys`, `libc`, `futures-util` | MIT OR Apache-2.0 |
| `if-addrs` | MIT OR BSD-3-Clause (`LICENSES/BSD-3-Clause.txt`) |
| `tokio` | MIT |
| `zbus` | MIT |

Transitive crate licenses are pinned by `sender/Cargo.lock`; all current
dependencies are permissive (MIT / Apache-2.0 / BSD / ISC / Zlib family). Use
`cargo metadata` or a license-audit tool (for example `cargo-license`) against
the lockfile if you need a complete machine-generated inventory for a
release.

## `png` crate (`sender`)

| Component | Version | License |
|---|---|---|
| `png` (decodes `design/logo/breezekeys-mark.png` for the Linux tray icon and writes the `hicolor` theme icons) | 0.17 (see `Cargo.lock`) | MIT OR Apache-2.0 |

## Tooling

- `tools/verify/DecodeQr.java` is original MIT code; the ZXing jar it loads at
  runtime is resolved from the Android Gradle cache and is not committed.
- Python helpers use only the Python standard library.

## Attribution requests

If you redistribute a built APK or firmware image, retain the license texts
above in the distribution (e.g. an open-source notices screen/README) and
comply with the upstream licenses for ESP-IDF, AndroidX, Shizuku, ZXing,
Gradle, and the bundled fonts.
