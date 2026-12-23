# BreezeKeys Design Assets

Canonical brand assets and design tokens for **BreezeKeys (轻风键鼠)**, derived
from the HB brand materials (`tokens.json` + the sloth/HB-balloon artwork).

## Files

| Path | Purpose |
|---|---|
| `tokens.json` | Canonical HB/BreezeKeys tokens (v1.0.0, verbatim source of truth) |
| `logo/breezekeys-original.jpg` | Canonical uploaded bridge/app artwork (1024×1024 JPEG) — do not crop/recolour |
| `logo/breezekeys-logo.png` | 1024×1024 lossless PNG of the bridge artwork |
| `logo/breezekeys-mark.png` | 512×512 bridge/app icon export |
| `logo/breezekeys-control-original.jpg` | Canonical uploaded **control-terminal** artwork (1024×1024 JPEG) |
| `logo/breezekeys-control-logo.png` | 1024×1024 lossless PNG of the control artwork |
| `logo/breezekeys-control-mark.png` | 512×512 control-terminal icon export |
| `android/ic_launcher_foreground.png` | 432×432 bridge adaptive foreground (108 dp @ xxxhdpi; artwork at 80% on `#FF8000`) |
| `android/ic_launcher_foreground_control.png` | 432×432 control-terminal adaptive foreground (artwork at 80% on `#1E1E24`) |
| `android/ic_launcher_monochrome.xml` | Android 13+ themed-icon monochrome layer, copied into both apps |
| `../packaging/linux/wifihid-target.png` | Linux desktop icon (same 512×512 mark) |
| `social-preview.html` / `social-preview.png` | 1280×640 GitHub social preview |
| `../android/app/src/main/res/drawable/ic_notification.xml` | Android monochrome notification glyph |
| `../android/control/src/main/java/.../ui/components/HbLogo.kt` | Compose lockup/mark drawing in the control app |
| `../sender/src/target/icon.rs` | Tray icon renderer (orange tile, white keyboard, charcoal keys, status dot) |
| `tools/make_icons.ps1` | Regenerates all raster icon derivatives from the source JPG |
| `tools/check_tokens.py` | CI check that tokens, code colours, and shipped assets stay in sync |

The bridge/app icon uses the orange uploaded artwork; the control terminal uses
its dark charcoal variant (orange HB balloon, white sloth, orange toggle). Both
are padded to Android's adaptive safe zone and shipped as 432px PNG layers.
The Linux desktop icon and README/social preview use the square 512px bridge
export.

## Colour tokens (from `tokens.json`)

| Token | Hex | Usage |
|---|---|---|
| `brand.primary` | `#FF8000` | Brand orange: tile, primary actions, balloon HB, launcher background |
| `brand.accent` | `#FF9F2A` | Background wave bands, secondary accents |
| `brand.dark` | `#1E1E24` | Charcoal: sloth, keys, primary text |
| `brand.white` | `#FFFFFF` | Balloon, keyboard body, Wi-Fi arcs, text on orange |
| `ui.primaryDark` | `#E06D00` | Pressed/deep orange |
| `ui.primarySoft` | `#FFF3E6` | Orange wash surfaces |
| `ui.graphite` | `#5A5A66` | Secondary text |
| `ui.muted` | `#8E8E99` | Muted labels |
| `ui.border` | `#E5E6EB` | Borders/dividers |
| `ui.subtle` | `#F7F8FA` | Page background |
| `darkMode.pageBg` | `#141418` | Dark page background |
| `darkMode.surface` | `#1E1E24` | Dark surface |
| `darkMode.border` | `#2E2E38` | Dark border |
| `darkMode.primarySoft` | `rgba(255,128,0,0.14)` (`0x24FF8000`) | Selected/soft orange on dark |
| `semantic.success` | `#10B981` / `#ECFDF5` | Connected / success |
| `semantic.warning` | `#F59E0B` / `#FFFBEB` | Warnings |
| `semantic.error` | `#EF4444` / `#FEF2F2` | Errors / auth failures |

The same colours drive the ESP32-C3 status LED tokens (`hardware.led` in
`tokens.json`): orange breathing = BLE pairing, orange fast blink = Wi-Fi
provisioning, green slow breathing = Wi-Fi ready, solid low `#F8FAFC` = all
ready, red double blink = auth failed.

## Typography

| Role | Family | Source |
|---|---|---|
| Display / brand | **Fredoka** (variable) | `android/control/src/main/res/font/fredoka_variable.ttf` (OFL 1.1) |
| Numeric / labels | **Plus Jakarta Sans** (variable) | `…/plus_jakarta_sans_variable.ttf` (OFL 1.1) |
| Mono (PSK/MAC/GATT) | **JetBrains Mono** (variable) | `…/jetbrains_mono_variable.ttf` (OFL 1.1) |
| Body (fallback) | Noto Sans SC / system CJK sans | platform fonts |

## Logo usage

- Use the uploaded orange artwork as the bridge/app icon, and the dark charcoal
  variant as the control-terminal icon; keep each canvas square.
- Android launchers apply their own mask to the padded adaptive foreground;
  do not add extra rounding to `ic_launcher_foreground.png`.
- Keep clear space of ≈ 8% of the tile around the artwork when placing it in
  layouts; minimum size 24 px for the icon mark, 48 px for the full lockup.
- Do not recolour the sloth, balloon, keyboard, or Wi-Fi arcs. The balloon
  always carries the orange **HB** wordmark on white; the sloth is charcoal
  `#1E1E24`, the keyboard/arcs are white.
- Tray icons remain a simplified programmatic glyph (orange tile + white
  keyboard + charcoal keys) with the white-ringed status dot: orange =
  waiting for pairing, green = connected.

## Verification

- 2026-12-23 on **farmer-3** (`HUAWEI BKL-AL20`, Android 10 / EMUI 10): both
  APKs installed via `pm install`; recents shows the bridge app with the orange
  artwork and the control terminal with its dark charcoal variant (see
  [`../docs/assets/launcher-icons-verified.png`](../docs/assets/launcher-icons-verified.png)).
  The EMUI installer required temporarily disabling `com.huawei.appmarket` for
  the sideload; it was re-enabled afterwards.

## Editing assets

1. Replace `logo/breezekeys-original.jpg` (bridge) or
   `logo/breezekeys-control-original.jpg` (control) with a new square 1024×1024
   source (or edit it) and update `tokens.json` if colours change.
2. Regenerate PNG exports, the Linux icon, and the Android adaptive foreground:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File design/tools/make_icons.ps1
```

3. Sync code colours if needed:
   - `android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Color.kt`
   - `android/app/src/main/java/com/codingme/wifihid/ui/Theme.kt`
   - `sender/src/target/icon.rs` (tray palette)
4. Regenerate the social preview (uses `logo/breezekeys-mark.png` and the
   Fredoka variable font):

```powershell
$edge = "C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
& $edge --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 `
  --window-size=1280,640 --allow-file-access-from-files --user-data-dir="$env:TEMP\bk-edge" `
  --screenshot="design\social-preview.png" `
  "file:///$((Resolve-Path design\social-preview.html).Path.Replace('\','/'))"
```

5. Run the sync check:

```bash
python3 design/tools/check_tokens.py
```

The check runs in CI (`.github/workflows/ci.yml`, Android job) and fails if a
token, palette constant, launcher background, raster export, or Android
foreground drifts.

## Licensing

The icon artwork and token files are original project assets covered by the
project MIT license. Bundled fonts remain under SIL OFL 1.1 — see
`LICENSES/fonts/` and `THIRD_PARTY_NOTICES.md`.

For GitHub repository settings → Social preview, upload
`design/social-preview.png`.
