//! Programmatic tray icons (design/tokens.json palette): an HB orange rounded
//! tile with a white keyboard, charcoal keys and a status dot (orange =
//! listening/waiting for a pairing, green = connected). Rendered as RGBA8 and
//! converted to the BGRA / big-endian ARGB layouts required by Win32 and
//! StatusNotifierItem.

pub const CHARCOAL: [f32; 4] = [0x1E as f32, 0x1E as f32, 0x24 as f32, 1.0];
pub const ORANGE: [f32; 4] = [0xFF as f32, 0x80 as f32, 0x00 as f32, 1.0];
pub const GREEN: [f32; 4] = [0x10 as f32, 0xB9 as f32, 0x81 as f32, 1.0];
pub const WHITE: [f32; 4] = [255.0, 255.0, 255.0, 1.0];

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

/// Renders a `size`×`size` RGBA8 icon (top-down rows).
pub fn render_rgba(size: u32, connected: bool) -> Vec<u8> {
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
    circle(
        &mut out,
        size,
        cx,
        cy,
        s * 0.175,
        if connected { GREEN } else { ORANGE },
    );
    out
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
}
