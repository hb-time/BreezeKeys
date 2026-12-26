//! Tray icons.
//!
//! Windows uses [`render_rgba`]: a programmatic HB orange rounded tile with a
//! white keyboard, charcoal keys and a status dot (orange = waiting for a
//! pairing, green = connected).
//!
//! Linux uses [`render_brand_rgba`]: the real brand artwork
//! `design/logo/breezekeys-mark.png` (orange sloth + HB balloon + Wi-Fi icon),
//! rounded into a tile and badged with the same status dot. The same renderer
//! writes the `hicolor` theme icons (`--dump-icons`) so the StatusNotifierItem
//! `IconName` and the launcher resolve to identical pixels.

use std::path::{Path, PathBuf};
use std::sync::OnceLock;

/// Embedded brand artwork (512×512 RGBA), shared with `packaging/linux`.
const BRAND_MARK_PNG: &[u8] = include_bytes!("../../../design/logo/breezekeys-mark.png");

/// Theme icon basenames for the two live states.
pub const THEME_ICON_WAITING: &str = "breezekeys-target";
pub const THEME_ICON_CONNECTED: &str = "breezekeys-target-connected";

/// Sizes written to `hicolor` (16 px panels up to 2× HiDPI and app switchers).
pub const THEME_ICON_SIZES: &[u32] = &[16, 22, 24, 32, 48, 64, 128, 256];

pub const CHARCOAL: [f32; 4] = [0x1E as f32, 0x1E as f32, 0x24 as f32, 1.0];
pub const ORANGE: [f32; 4] = [0xFF as f32, 0x80 as f32, 0x00 as f32, 1.0];
pub const GREEN: [f32; 4] = [0x10 as f32, 0xB9 as f32, 0x81 as f32, 1.0];
pub const AMBER: [f32; 4] = [0xF5 as f32, 0x9E as f32, 0x0B as f32, 1.0];
pub const MUTED: [f32; 4] = [0x94 as f32, 0xA3 as f32, 0xB8 as f32, 1.0];
pub const WHITE: [f32; 4] = [255.0, 255.0, 255.0, 1.0];

/// The four live tray states. Bytes are shown via the badge colour; the tooltip
/// carries the matching wording.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TrayIconState {
    /// Listener not running yet (startup or fatal bind error).
    NotListening,
    /// Listening, no controller paired yet.
    WaitingPair,
    /// Pairing exists from this or a previous run, no live session.
    PairedIdle,
    /// At least one authenticated session is live.
    Connected,
}

impl TrayIconState {
    pub fn badge(self) -> [f32; 4] {
        match self {
            TrayIconState::NotListening => MUTED,
            TrayIconState::WaitingPair => ORANGE,
            TrayIconState::PairedIdle => AMBER,
            TrayIconState::Connected => GREEN,
        }
    }
}

fn blend(dst: &mut [u8], size: u32, x: i32, y: i32, color: [f32; 4], coverage: f32) {
    if x < 0 || y < 0 || x >= size as i32 || y >= size as i32 || coverage <= 0.0 {
        return;
    }
    let idx = ((y as u32 * size + x as u32) * 4) as usize;
    let a = (color[3] * coverage).clamp(0.0, 1.0);
    let da = dst[idx + 3] as f32 / 255.0;
    let out_a = a + da * (1.0 - a);
    if out_a <= 0.0 {
        return;
    }
    for c in 0..3 {
        let dc = dst[idx + c] as f32;
        let out = (color[c] * a + dc * da * (1.0 - a)) / out_a;
        dst[idx + c] = out.round().clamp(0.0, 255.0) as u8;
    }
    dst[idx + 3] = (out_a * 255.0).round().clamp(0.0, 255.0) as u8;
}

fn rounded_rect(
    dst: &mut [u8],
    size: u32,
    x0: f32,
    y0: f32,
    x1: f32,
    y1: f32,
    radius: f32,
    color: [f32; 4],
) {
    let r = radius.min((x1 - x0) * 0.5).min((y1 - y0) * 0.5);
    let cxl = x0 + r;
    let cxr = x1 - r;
    let cyt = y0 + r;
    let cyb = y1 - r;
    let px0 = x0.floor().max(0.0) as i32;
    let py0 = y0.floor().max(0.0) as i32;
    let px1 = x1.ceil().min(size as f32) as i32;
    let py1 = y1.ceil().min(size as f32) as i32;
    for py in py0..py1 {
        for px in px0..px1 {
            let cx = px as f32 + 0.5;
            let cy = py as f32 + 0.5;
            if cx < x0 || cx > x1 || cy < y0 || cy > y1 {
                continue;
            }
            // Distance from the inner rectangle: zero in the straight parts,
            // circular around the four corners. Inside when distance <= radius.
            let qx = cx.clamp(cxl, cxr);
            let qy = cy.clamp(cyt, cyb);
            let (dx, dy) = (cx - qx, cy - qy);
            let inside = dx == 0.0 && dy == 0.0 || (dx * dx + dy * dy).sqrt() <= r;
            if inside {
                blend(dst, size, px, py, color, 1.0);
            }
        }
    }
}

fn circle(dst: &mut [u8], size: u32, cx: f32, cy: f32, radius: f32, color: [f32; 4]) {
    let (x0, y0, x1, y1) = (cx - radius, cy - radius, cx + radius, cy + radius);
    let px0 = x0.floor().max(0.0) as i32;
    let py0 = y0.floor().max(0.0) as i32;
    let px1 = x1.ceil().min(size as f32) as i32;
    let py1 = y1.ceil().min(size as f32) as i32;
    for py in py0..py1 {
        for px in px0..px1 {
            let dx = px as f32 + 0.5 - cx;
            let dy = py as f32 + 0.5 - cy;
            let d = (dx * dx + dy * dy).sqrt();
            if d <= radius {
                // 1px soft edge for anti-aliasing.
                let coverage = (radius - d + 0.5).clamp(0.0, 1.0);
                blend(dst, size, px, py, color, coverage);
            }
        }
    }
}

/// Renders a `size`×`size` RGBA8 icon (top-down rows) for one tray state.
pub fn render_state_rgba(size: u32, state: TrayIconState) -> Vec<u8> {
    let s = size as f32;
    let mut out = vec![0u8; (size * size * 4) as usize];

    // Orange rounded tile.
    rounded_rect(
        &mut out,
        size,
        s * 0.04,
        s * 0.04,
        s * 0.96,
        s * 0.96,
        s * 0.22,
        ORANGE,
    );

    // White keyboard body.
    rounded_rect(
        &mut out,
        size,
        s * 0.15,
        s * 0.25,
        s * 0.85,
        s * 0.66,
        s * 0.07,
        WHITE,
    );
    // Keys (3 rows of 6 + a space bar).
    let key_w = s * 0.075;
    let key_h = s * 0.05;
    for row in 0..3 {
        let y = s * (0.325 + row as f32 * 0.085);
        for col in 0..6 {
            let x = s * 0.205 + col as f32 * s * 0.1005;
            rounded_rect(
                &mut out,
                size,
                x,
                y,
                x + key_w,
                y + key_h,
                s * 0.012,
                CHARCOAL,
            );
        }
    }
    rounded_rect(
        &mut out,
        size,
        s * 0.30,
        s * 0.575,
        s * 0.70,
        s * 0.575 + key_h,
        s * 0.012,
        CHARCOAL,
    );

    // Status badge: white ring + colored dot at the lower-right corner.
    let cx = s * 0.765;
    let cy = s * 0.765;
    circle(&mut out, size, cx, cy, s * 0.235, WHITE);
    circle(&mut out, size, cx, cy, s * 0.175, state.badge());
    out
}

/// Backwards-compatible two-state wrapper used by the Linux theme icon dump.
pub fn render_rgba(size: u32, connected: bool) -> Vec<u8> {
    let state = if connected {
        TrayIconState::Connected
    } else {
        TrayIconState::WaitingPair
    };
    render_state_rgba(size, state)
}

// ---------------------------------------------------------------------------
// Brand artwork renderer (Linux tray + hicolor theme icons)
// ---------------------------------------------------------------------------

/// Decodes the embedded brand artwork once (512×512 RGBA).
fn brand_mark() -> &'static (u32, Vec<u8>) {
    static MARK: OnceLock<(u32, Vec<u8>)> = OnceLock::new();
    MARK.get_or_init(|| {
        let decoder = png::Decoder::new(std::io::Cursor::new(BRAND_MARK_PNG));
        let mut reader = decoder.read_info().expect("brand artwork is a valid PNG");
        let mut buf = vec![0; reader.output_buffer_size()];
        let info = reader.next_frame(&mut buf).expect("decode brand artwork");
        assert!(
            matches!(info.color_type, png::ColorType::Rgba | png::ColorType::Rgb),
            "brand artwork must have no palette/alpha-index"
        );
        buf.truncate(info.buffer_size());
        (info.width, buf)
    })
}

/// Area-average downscale of the brand artwork. Averages premultiplied values
/// so semi-transparent edges do not darken into grey fringes.
fn sample_brand(size: u32, x: u32, y: u32) -> [u8; 4] {
    let mark = brand_mark();
    let src_size = mark.0;
    let src: &[u8] = &mark.1;
    let scale = src_size as f32 / size as f32;
    let x0 = (x as f32 * scale).floor() as u32;
    let y0 = (y as f32 * scale).floor() as u32;
    let x1 = (((x + 1) as f32 * scale).ceil() as u32)
        .max(x0 + 1)
        .min(src_size);
    let y1 = (((y + 1) as f32 * scale).ceil() as u32)
        .max(y0 + 1)
        .min(src_size);
    let mut sum = [0f32; 4];
    let mut weight = 0f32;
    for sy in y0..y1 {
        for sx in x0..x1 {
            let i = ((sy * src_size + sx) * 4) as usize;
            let a = src[i + 3] as f32 / 255.0;
            sum[0] += src[i] as f32 * a;
            sum[1] += src[i + 1] as f32 * a;
            sum[2] += src[i + 2] as f32 * a;
            sum[3] += a;
            weight += 1.0;
        }
    }
    if weight == 0.0 || sum[3] <= f32::EPSILON {
        return [0, 0, 0, 0];
    }
    let alpha = (sum[3] / weight * 255.0).round().clamp(0.0, 255.0) as u8;
    let inv = 1.0 / sum[3];
    [
        (sum[0] * inv).round().clamp(0.0, 255.0) as u8,
        (sum[1] * inv).round().clamp(0.0, 255.0) as u8,
        (sum[2] * inv).round().clamp(0.0, 255.0) as u8,
        alpha,
    ]
}

/// Clips the artwork to a rounded tile (transparent corners), like the
/// launcher icon, so the panel icon does not read as a hard orange square.
fn apply_rounded_mask(dst: &mut [u8], size: u32, radius_ratio: f32) {
    let s = size as f32;
    let r = s * radius_ratio;
    for py in 0..size {
        for px in 0..size {
            let cx = px as f32 + 0.5;
            let cy = py as f32 + 0.5;
            let qx = cx.clamp(r, s - r);
            let qy = cy.clamp(r, s - r);
            if cx < r || cx > s - r || cy < r || cy > s - r {
                let d = (cx - qx).hypot(cy - qy);
                let coverage = (r - d).clamp(0.0, 1.0);
                let idx = ((py * size + px) * 4) as usize;
                dst[idx + 3] = (dst[idx + 3] as f32 * coverage).round() as u8;
            }
        }
    }
}

/// Renders the brand artwork at `size`×`size` (top-down RGBA8) with the state
/// badge: white ring + orange (waiting) / green (connected) dot in the corner.
pub fn render_brand_rgba(size: u32, connected: bool) -> Vec<u8> {
    let mut out = vec![0u8; (size * size * 4) as usize];
    for y in 0..size {
        for x in 0..size {
            let px = sample_brand(size, x, y);
            let i = ((y * size + x) * 4) as usize;
            out[i..i + 4].copy_from_slice(&px);
        }
    }
    apply_rounded_mask(&mut out, size, 0.18);

    // Status badge: big enough to read on a 16 px panel, small enough to keep
    // the sloth/balloon artwork recognizable.
    let s = size as f32;
    let (cx, cy) = (s * 0.795, s * 0.795);
    circle(&mut out, size, cx, cy, s * 0.185, WHITE);
    circle(
        &mut out,
        size,
        cx,
        cy,
        s * 0.125,
        if connected { GREEN } else { ORANGE },
    );
    out
}

/// Brand icon in StatusNotifierItem ARGB32 (network byte order).
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub fn brand_argb32(size: u32, connected: bool) -> Vec<u8> {
    to_argb32_be(&render_brand_rgba(size, connected))
}

fn write_png(path: &Path, rgba: &[u8], size: u32) -> std::io::Result<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let file = std::fs::File::create(path)?;
    let mut encoder = png::Encoder::new(std::io::BufWriter::new(file), size, size);
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder
        .write_header()
        .map_err(|e| std::io::Error::other(e.to_string()))?;
    writer
        .write_image_data(rgba)
        .map_err(|e| std::io::Error::other(e.to_string()))?;
    Ok(())
}

/// Writes `hicolor/<size>x<size>/apps/{breezekeys-target,-connected}.png`
/// under `hicolor` (e.g. `/usr/share/icons/hicolor`). Used by the installers
/// (`wifihid-target --dump-icons <hicolor>`) so the StatusNotifierItem
/// `IconName` resolves to the exact same pixels as the in-process pixmaps.
pub fn dump_theme_icons(hicolor: &Path) -> std::io::Result<Vec<PathBuf>> {
    let mut written = Vec::new();
    for &size in THEME_ICON_SIZES {
        for (name, connected) in [(THEME_ICON_WAITING, false), (THEME_ICON_CONNECTED, true)] {
            let path = hicolor
                .join(format!("{size}x{size}"))
                .join("apps")
                .join(format!("{name}.png"));
            write_png(&path, &render_brand_rgba(size, connected), size)?;
            written.push(path);
        }
    }
    Ok(written)
}

/// RGBA8 -> BGRA8 (32bpp DIB layout used by `CreateDIBSection`).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn to_bgra(rgba: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(rgba.len());
    for px in rgba.chunks_exact(4) {
        out.extend_from_slice(&[px[2], px[1], px[0], px[3]]);
    }
    out
}

/// RGBA8 -> network byte order ARGB32 (StatusNotifierItem `IconPixmap`).
#[cfg_attr(not(target_os = "linux"), allow(dead_code))]
pub fn to_argb32_be(rgba: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(rgba.len());
    for px in rgba.chunks_exact(4) {
        out.extend_from_slice(&[px[3], px[0], px[1], px[2]]);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pixel(rgba: &[u8], size: u32, x: u32, y: u32) -> [u8; 4] {
        let i = ((y * size + x) * 4) as usize;
        [rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]]
    }

    #[test]
    fn icon_has_tile_keyboard_and_status_dot() {
        let size = 32;
        let rgba = render_rgba(size, false);
        assert_eq!(rgba.len(), (size * size * 4) as usize);
        // Corner transparent, tile center near keyboard body is white.
        assert_eq!(pixel(&rgba, size, 0, 0)[3], 0);
        assert!(pixel(&rgba, size, 16, 9)[0] > 230); // keyboard body
                                                     // Status dot differs between waiting (orange) and connected (green).
        let dot_wait = pixel(&rgba, size, 25, 25);
        let rgba_conn = render_rgba(size, true);
        let dot_conn = pixel(&rgba_conn, size, 25, 25);
        assert!(
            dot_wait[0] > 220 && dot_wait[1] > 100 && dot_wait[1] < 170 && dot_wait[2] < 40,
            "orange dot {dot_wait:?}"
        );
        assert!(
            dot_conn[0] < 40 && dot_conn[1] > 150 && dot_conn[2] > 100,
            "green dot {dot_conn:?}"
        );
    }

    #[test]
    fn four_tray_states_have_distinct_badges() {
        let size = 32;
        let states = [
            TrayIconState::NotListening,
            TrayIconState::WaitingPair,
            TrayIconState::PairedIdle,
            TrayIconState::Connected,
        ];
        let mut badges = Vec::new();
        for state in states {
            let rgba = render_state_rgba(size, state);
            let p = pixel(&rgba, size, 25, 25);
            assert_eq!(p[3], 255, "{state:?} badge must be opaque: {p:?}");
            badges.push((state, p[..3].to_vec()));
        }
        for i in 0..badges.len() {
            for j in i + 1..badges.len() {
                assert_ne!(
                    badges[i].1, badges[j].1,
                    "{:?} and {:?} must not share a badge colour",
                    badges[i].0, badges[j].0
                );
            }
        }
    }

    #[test]
    fn conversions_match_platform_layouts() {
        let rgba = [0x11, 0x22, 0x33, 0x44];
        assert_eq!(to_bgra(&rgba), vec![0x33, 0x22, 0x11, 0x44]);
        assert_eq!(to_argb32_be(&rgba), vec![0x44, 0x11, 0x22, 0x33]);
    }

    #[test]
    fn icons_scale_to_small_sizes() {
        for size in [16u32, 22, 32, 48, 64] {
            let rgba = render_rgba(size, true);
            assert_eq!(rgba.len(), (size * size * 4) as usize);
            let alpha_sum: u32 = rgba.chunks_exact(4).map(|p| p[3] as u32).sum();
            assert!(alpha_sum > 0, "icon {size} must not be empty");
        }
    }

    #[test]
    fn brand_icon_is_the_orange_artwork_with_state_badge() {
        for size in [16u32, 22, 24, 32, 48, 64] {
            let waiting = render_brand_rgba(size, false);
            let connected = render_brand_rgba(size, true);
            assert_eq!(waiting.len(), (size * size * 4) as usize);

            // Rounded tile: corners are transparent.
            for (x, y) in [(0, 0), (size - 1, 0), (0, size - 1), (size - 1, size - 1)] {
                assert_eq!(
                    pixel(&waiting, size, x, y)[3],
                    0,
                    "corner must be transparent at {size}px"
                );
            }

            // The brand orange (255,128,0 family) fills the top-left quadrant.
            let mut orange = 0;
            for y in 0..size / 2 {
                for x in 0..size / 4 {
                    let p = pixel(&waiting, size, x, y);
                    if p[3] > 200 && p[0] > 180 && (60..=190).contains(&p[1]) && p[2] < 90 {
                        orange += 1;
                    }
                }
            }
            assert!(orange > 0, "brand orange missing at {size}px");

            // Badge centre carries the state colour.
            let bx = (size as f32 * 0.795) as u32;
            let by = (size as f32 * 0.795) as u32;
            let w = pixel(&waiting, size, bx, by);
            let c = pixel(&connected, size, bx, by);
            assert!(
                c[1] as i32 > w[1] as i32 + 40,
                "connected badge must be greener at {size}px: {w:?} vs {c:?}"
            );
        }
    }

    #[test]
    fn dump_theme_icons_writes_decodable_pngs() {
        let dir = std::env::temp_dir().join(format!("breezekeys-hicolor-{}", std::process::id()));
        let files = dump_theme_icons(&dir).expect("dump icons");
        assert_eq!(files.len(), THEME_ICON_SIZES.len() * 2);
        for file in &files {
            let name = file.file_name().unwrap().to_string_lossy().to_string();
            assert!(
                name == "breezekeys-target.png" || name == "breezekeys-target-connected.png",
                "unexpected icon name {name}"
            );
            let decoder = png::Decoder::new(std::fs::File::open(file).expect("open png"));
            let mut reader = decoder.read_info().expect("png header");
            let mut buf = vec![0; reader.output_buffer_size()];
            let info = reader.next_frame(&mut buf).expect("png data");
            assert_eq!(info.color_type, png::ColorType::Rgba);
            assert_eq!(info.width, info.height);
        }
        std::fs::remove_dir_all(&dir).ok();
    }
}
