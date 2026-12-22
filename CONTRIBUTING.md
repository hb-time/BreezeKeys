# Contributing

Thanks for taking the time to improve BreezeKeys. This project spans Android,
Rust, C11/NDK, ESP-IDF firmware, and Linux desktop packaging, so keep changes
scoped to one surface where possible and include the evidence that proves them.

## Before you start

- Read `README.md`, `AGENTS.md`, and the relevant `docs/verify-phase*.md`.
- Search existing issues/PRs first; this repository currently has no public
  remote configured, so coordinate with the repository owner before large
  changes.
- For security-sensitive changes (authentication, crypto, UHID lifecycle,
  input injection), open a private channel with the owner instead of posting
  exploit details publicly.

## Development setup

Requirements:

- Rust 1.95+ (MSVC toolchain on Windows, GNU on Linux) and `rustfmt`.
- JDK 17, Android SDK 35, NDK 27.2.12479018 for Android builds.
- CMake 3.22+ and Ninja for native builds.
- PlatformIO + ESP-IDF 5.4 toolchain for firmware (`cd esp && pio run -e esp32c3`).
- Python 3.10+ for helper scripts (standard library only).

Optional environment variables are documented in `.env.example`; the helpers
also auto-detect common SDK/JDK/Python locations.

## Workflow

1. Create a focused branch (for example `feat/tray-shortcut`).
2. Keep the build green:
   - `cd sender && cargo fmt --all --check && cargo test && cargo build --release`
   - `cmake -S native -B native/build -DWIFI_HID_BUILD_TOOLS=ON && cmake --build native/build -j && ctest --test-dir native/build --output-on-failure`
   - `cd android && ./gradlew :control:testDebugUnitTest --console=plain`
   - Linux target: `bash tools/verify/phase9_linux.sh` and
     `bash tools/verify/phase9_linux_desktop.sh` (as root for `/dev/uinput`).
3. Add or update tests with the change. Pure logic belongs in host/JVM tests;
   device-only behavior belongs in the phase verification scripts with
   captured output.
4. Update documentation (`README.md`, `docs/`, `CHANGELOG.md`) truthfully.
   Mark anything you could not verify as an explicit limitation.
5. Commit in small, coherent steps with imperative subject lines, e.g.
   `fix(linux): keep PSK on uninstall unless --purge`.

## Code style

- Rust: `cargo fmt` (edition 2021); `cargo clippy` should not add new warnings
  (the historical codebase still carries some).
- Kotlin: official Kotlin style; Compose UI code follows the existing
  screen/state/view-model split.
- C: C11, `-Wall -Wextra -Werror`; keep the UHID/crypto code dependency-free
  (libc only).
- Shell/PowerShell: quote paths, avoid user-specific defaults, and support
  `--help`/parameter documentation.
- Documentation: Chinese prose with English identifiers, as in the existing
  docs.

## Tests and evidence

- Do not report a test or build as passing unless you ran it and can show the
  command/output.
- Record device models, OS versions, and ports, but **redact** SSIDs, Wi-Fi
  passwords, PSKs, MAC addresses, serial numbers, and user-specific paths.
- Use throwaway PSKs in fixtures (`000102…1e1f` or generated per run); never
  commit a real key.
- Generated artifacts (APKs, firmware images, `target/`, `.pio/`, Gradle/CMake
  caches, logs) belong in `.gitignore`, not in a commit.

## Licensing

Project code is MIT-licensed (see `LICENSE`); third-party notices and license
texts are in `THIRD_PARTY_NOTICES.md` and `LICENSES/`. By contributing you
agree that your contribution may be distributed under the project's MIT
license. Do not add dependencies or assets with incompatible terms.

The copyright holder line in `LICENSE` is intentionally a placeholder until
the project owner confirms the legal entity; do not invent an author.
