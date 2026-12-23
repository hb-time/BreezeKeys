# BreezeKeys Design Assets

Canonical brand assets and design tokens for **BreezeKeys (轻风键鼠)**, derived
from the HB brand materials (`tokens.json` + the sloth/HB-balloon artwork).

## Files

| Path | Purpose |
|---|---|
| `tokens.json` | Canonical HB/BreezeKeys tokens (v1.0.0, verbatim source of truth) |
| `logo/breezekeys-logo.svg` / `.png` | Primary 1024×1024 logo (orange tile, waves, Wi-Fi arcs, keyboard, sloth + HB balloon) |
| `logo/breezekeys-mark.svg` / `.png` | 512×512 mark/app icon (same artwork, compact) |
| `android/ic_launcher_foreground.xml` | Canonical adaptive-icon foreground, copied into both Android apps' `drawable/ic_launcher_foreground.xml` |
| `android/ic_launcher_monochrome.xml` | Android 13+ themed-icon monochrome layer (Wi-Fi arcs + keyboard + HB balloon ring), copied into both apps; declared in all four adaptive-icon XMLs |
| `../packaging/linux/wifihid-target.svg` | Linux desktop icon (same mark, 256×256 declared) |
| `social-preview.html` / `social-preview.png` | 1280×640 GitHub social preview (logo + Fredoka wordmark + tagline) |
| `../android/app/src/main/res/drawable/ic_notification.xml` | Android monochrome notification glyph (Wi-Fi arcs + keyboard) |
| `../android/control/src/main/java/.../ui/components/HbLogo.kt` | Compose lockup/mark drawing in the control app |
| `../sender/src/target/icon.rs` | Windows/Linux tray icon renderer (orange tile, white keyboard, charcoal keys, status dot) |
| `tools/check_tokens.py` | CI check that tokens, code colours, and shipped assets stay in sync |

PNG previews are rasterized from the SVGs with Microsoft Edge headless; the
SVGs are the source of truth.

## Colour tokens (from `tokens.json`)

| Token | Hex | Usage |
|---|---|---|
| `brand.primary` | `#FF8000` | Brand orange: tiles, primary actions, balloon "HB", launcher background |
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

- Use the **logo tile** (orange background, rounded corners) on light, dark,
  and transparent surfaces; it already contains its own orange field.
- Keep clear space of at least one key-width (≈ 8% of the tile) around the
  tile; minimum size 24 px for the mark, 48 px for the full lockup.
- Do not recolour the sloth, balloon, keyboard, or Wi-Fi arcs, and do not
  place the sloth/balloon outside the orange tile without the tile background.
- The balloon always carries the orange **HB** wordmark on white; the sloth is
  charcoal `#1E1E24`, the keyboard/arcs are white.
- Tray icons use the orange tile + white keyboard + charcoal keys, with the
  white-ringed status dot: orange = waiting for pairing, green = connected.

## Editing assets

1. Update `tokens.json` first (it is the source of truth).
2. Sync code colours in:
   - `android/control/src/main/java/com/codingme/wifihid/control/ui/theme/Color.kt`
   - `android/app/src/main/java/com/codingme/wifihid/ui/Theme.kt`
   - `sender/src/target/icon.rs` (tray palette)
3. Edit `design/logo/breezekeys-mark.svg`; regenerate `breezekeys-logo.svg`
   (1024×1024) and `packaging/linux/wifihid-target.svg` (256×256) from it, and
   keep `android/ic_launcher_foreground.xml` in both apps identical to
   `design/android/ic_launcher_foreground.xml`.
4. Re-render PNG previews (Windows, Edge headless):

```powershell
$edge = "C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
& $edge --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 `
  --window-size=512,512 --user-data-dir="$env:TEMP\bk-edge" `
  --screenshot="design\logo\breezekeys-mark.png" `
  "file:///$((Resolve-Path design\logo\breezekeys-mark.svg).Path.Replace('\','/'))"
```

5. Run the sync check:

```bash
python3 design/tools/check_tokens.py
```

The check runs in CI (`.github/workflows/ci.yml`, Android job) and fails if a
token, palette constant, launcher background, or canonical foreground drifts.

## Licensing

The logo, icon, and token files are original project assets covered by the
project MIT license. Bundled fonts remain under SIL OFL 1.1 — see
`LICENSES/fonts/` and `THIRD_PARTY_NOTICES.md`.

For GitHub repository settings → Social preview, upload
`design/social-preview.png` (rendered from `design/social-preview.html`).
