//! Pairing QR helpers for the desktop targets: encode the `wifihid://` URI as
//! a QR matrix (pure Rust `qrcode` crate) and render it as Unicode half blocks
//! (terminal), SVG (Linux/`xdg-open`) or module coordinates (Win32 GDI window).

use anyhow::{anyhow, Result};

/// Pairing URI understood by the BreezeKeys control terminal and host senders:
///
///   wifihid://<ipv4>:<port>/?psk=<64 hex>&bus=virtual&enc=1
pub fn pairing_uri(ip: &str, port: u16, psk: &[u8; 32], bus: &str, enc: bool) -> String {
    let mut hex = String::with_capacity(64);
    for b in psk {
        hex.push_str(&format!("{b:02x}"));
    }
    format!(
        "wifihid://{ip}:{port}/?psk={hex}&bus={bus}{}",
        if enc { "&enc=1" } else { "" }
    )
}

/// Square QR matrix; `modules[y * width + x] == true` means a dark module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct QrMatrix {
    pub width: usize,
    pub modules: Vec<bool>,
}

impl QrMatrix {
    pub fn dark(&self, x: usize, y: usize) -> bool {
        if x >= self.width || y >= self.width {
            return false;
        }
        self.modules[y * self.width + x]
    }

    /// Compact terminal rendering using one character per two vertical modules.
    pub fn render_terminal(&self, quiet: usize) -> String {
        let n = self.width;
        let cols = n + quiet * 2;
        let rows = (n + quiet * 2 + 1) / 2 * 2;
        let mut out = String::with_capacity((cols + 1) * (rows / 2));
        for r in (0..rows).step_by(2) {
            for c in 0..cols {
                let top = self.dark_quiet(c as isize - quiet as isize, r as isize - quiet as isize);
                let bot =
                    self.dark_quiet(c as isize - quiet as isize, r as isize + 1 - quiet as isize);
                out.push(match (top, bot) {
                    (true, true) => '█',
                    (true, false) => '▀',
                    (false, true) => '▄',
                    (false, false) => ' ',
                });
            }
            out.push('\n');
        }
        out
    }

    fn dark_quiet(&self, x: isize, y: isize) -> bool {
        if x < 0 || y < 0 {
            return false;
        }
        self.dark(x as usize, y as usize)
    }

    /// Standalone SVG with a white quiet zone (2-4 modules) and crisp edges.
    #[cfg_attr(not(target_os = "linux"), allow(dead_code))]
    pub fn render_svg(&self, module_px: u32, quiet: u32) -> String {
        let n = self.width as u32;
        let side = (n + quiet * 2) * module_px;
        let mut out = String::with_capacity(self.modules.len() * 12 + 256);
        out.push_str(&format!(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{side}\" height=\"{side}\" viewBox=\"0 0 {side} {side}\" shape-rendering=\"crispEdges\">\n"
        ));
        out.push_str("<rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/>\n");
        out.push_str("<path fill=\"#1e1e24\" d=\"");
        for y in 0..self.width {
            let mut x = 0;
            while x < self.width {
                if self.dark(x, y) {
                    let start = x;
                    while x < self.width && self.dark(x, y) {
                        x += 1;
                    }
                    let w = (x - start) as u32 * module_px;
                    out.push_str(&format!(
                        "M{} {}h{w}v{module_px}h-{w}z",
                        (start as u32 + quiet) * module_px,
                        (y as u32 + quiet) * module_px
                    ));
                } else {
                    x += 1;
                }
            }
        }
        out.push_str("\"/>\n</svg>\n");
        out
    }
}

/// Encodes `text` as a QR code (automatic version / error correction level M).
pub fn encode(text: &str) -> Result<QrMatrix> {
    let code =
        qrcode::QrCode::new(text.as_bytes()).map_err(|e| anyhow!("QR encode failed: {e}"))?;
    let width = code.width();
    let modules: Vec<bool> = code
        .to_colors()
        .into_iter()
        .map(|c| c == qrcode::types::Color::Dark)
        .collect();
    if modules.len() != width * width {
        return Err(anyhow!("unexpected QR matrix size"));
    }
    Ok(QrMatrix { width, modules })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pairing_uri_matches_protocol_format() {
        let mut psk = [0u8; 32];
        psk[0] = 0xfa;
        psk[31] = 0x0e;
        let uri = pairing_uri("192.168.2.204", 37650, &psk, "virtual", true);
        assert!(uri.starts_with("wifihid://192.168.2.204:37650/?psk=fa000000"));
        assert!(uri.ends_with("000e&bus=virtual&enc=1"));
        assert_eq!(
            uri.len(),
            "wifihid://192.168.2.204:37650/?psk=".len() + 64 + "&bus=virtual&enc=1".len()
        );
        assert!(!pairing_uri("1.2.3.4", 1, &psk, "virtual", false).contains("enc=1"));
    }

    #[test]
    fn encodes_uri_into_a_scannable_matrix() {
        let mut psk = [0u8; 32];
        for (i, b) in psk.iter_mut().enumerate() {
            *b = (i as u8).wrapping_mul(7).wrapping_add(3);
        }
        let uri = pairing_uri("192.168.2.204", 37650, &psk, "virtual", true);
        let qr = encode(&uri).expect("QR encode");
        assert!(qr.width >= 21 && qr.width % 4 == 1, "valid QR version size");
        assert_eq!(qr.modules.len(), qr.width * qr.width);
        assert!(!qr.dark(qr.width, 0));
        // Finder patterns: the three 7x7 corners start with dark modules.
        for (x, y) in [(0, 0), (qr.width - 7, 0), (0, qr.width - 7)] {
            for dy in 0..7 {
                for dx in 0..7 {
                    let border = dx == 0 || dy == 0 || dx == 6 || dy == 6;
                    let core = (2..=4).contains(&dx) && (2..=4).contains(&dy);
                    assert_eq!(
                        qr.dark(x + dx, y + dy),
                        border || core,
                        "finder module at ({x}+{dx}, {y}+{dy})"
                    );
                }
            }
        }
        // Timing pattern on row 6 alternates dark/light.
        for x in (8..qr.width - 8).step_by(2) {
            assert!(qr.dark(x, 6));
            assert!(!qr.dark(x + 1, 6));
        }
    }

    #[test]
    fn terminal_and_svg_renderers_are_well_formed() {
        let qr = encode("wifihid://192.168.2.204:37650/?psk=00&bus=virtual&enc=1").unwrap();
        let term = qr.render_terminal(2);
        let lines: Vec<&str> = term.lines().collect();
        assert_eq!(lines.len(), (qr.width + 4 + 1) / 2 * 2 / 2);
        assert_eq!(lines[0].chars().count(), qr.width + 4);
        assert!(term.contains('█') && term.contains('▀') && term.contains('▄'));
        let svg = qr.render_svg(6, 4);
        assert!(svg.starts_with("<svg "));
        assert!(svg.contains("fill=\"#1e1e24\""));
        assert!(svg.trim_end().ends_with("</svg>"));
        assert!(svg.contains(&format!("width=\"{}\"", (qr.width as u32 + 8) * 6)));
    }
}
