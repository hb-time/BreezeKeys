//! Connection URI and PSK parsing.
//!
//! The phone app shows this URI in its QR code:
//!
//!   wifihid://<phone-ipv4>:<port>/?psk=<64 hex chars>&bus=<virtual|usb>[&enc=1]
//!
//! `bus` is optional (default `virtual`); `enc=1` asks the sender to negotiate
//! the optional ChaCha20-Poly1305 record layer (Phase 6); unknown query
//! parameters are ignored so the format can grow. PSK decoding accepts 64 hex
//! chars or the 32 raw bytes in a key file (trailing whitespace trimmed).

use anyhow::{anyhow, bail, Context, Result};
use std::path::Path;

pub const URI_SCHEME: &str = "wifihid://";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BusMode {
    Virtual,
    Usb,
}

impl BusMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            BusMode::Virtual => "virtual",
            BusMode::Usb => "usb",
        }
    }
}

#[derive(Clone)]
pub struct ConnectTarget {
    pub host: String,
    pub port: u16,
    pub psk: [u8; 32],
    pub bus: BusMode,
    /// From the URI `enc=1` parameter: negotiate the encrypted record layer.
    pub encrypt: bool,
}

impl std::fmt::Debug for ConnectTarget {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        // Never print the PSK.
        f.debug_struct("ConnectTarget")
            .field("host", &self.host)
            .field("port", &self.port)
            .field("psk", &"<32 bytes redacted>")
            .field("bus", &self.bus)
            .field("encrypt", &self.encrypt)
            .finish()
    }
}

impl Drop for ConnectTarget {
    fn drop(&mut self) {
        self.psk.fill(0);
    }
}

impl ConnectTarget {
    pub fn from_parts(
        host: &str,
        port: u16,
        psk: [u8; 32],
        bus: BusMode,
        encrypt: bool,
    ) -> Result<Self> {
        let host = host.trim();
        if host.is_empty() {
            bail!("host must not be empty");
        }
        if host.contains('/') || host.contains(' ') {
            bail!("invalid host '{host}'");
        }
        Ok(Self {
            host: host.to_string(),
            port,
            psk,
            bus,
            encrypt,
        })
    }

    #[allow(dead_code)]
    pub fn uri(&self) -> String {
        let mut out = format!(
            "{}{}:{}/?psk={}&bus={}",
            URI_SCHEME,
            self.host,
            self.port,
            hex_encode(&self.psk),
            self.bus.as_str()
        );
        if self.encrypt {
            out.push_str("&enc=1");
        }
        out
    }
}

#[allow(dead_code)]
pub fn hex_encode(data: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut out = String::with_capacity(data.len() * 2);
    for &b in data {
        out.push(DIGITS[(b >> 4) as usize] as char);
        out.push(DIGITS[(b & 0x0f) as usize] as char);
    }
    out
}

fn hex_val(c: u8) -> Option<u8> {
    match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'a'..=b'f' => Some(c - b'a' + 10),
        b'A'..=b'F' => Some(c - b'A' + 10),
        _ => None,
    }
}

pub fn hex_decode(text: &str) -> Result<Vec<u8>> {
    let bytes = text.as_bytes();
    if bytes.len() % 2 != 0 {
        bail!(
            "hex string has an odd number of characters ({})",
            bytes.len()
        );
    }
    let mut out = Vec::with_capacity(bytes.len() / 2);
    for pair in bytes.chunks_exact(2) {
        let hi = hex_val(pair[0])
            .ok_or_else(|| anyhow!("invalid hex character '{}'", pair[0] as char))?;
        let lo = hex_val(pair[1])
            .ok_or_else(|| anyhow!("invalid hex character '{}'", pair[1] as char))?;
        out.push((hi << 4) | lo);
    }
    Ok(out)
}

/// Parses a 64-character hex PSK into exactly 32 bytes.
pub fn parse_psk_hex(text: &str) -> Result<[u8; 32]> {
    let trimmed = text.trim();
    let bytes = hex_decode(trimmed).context("PSK is not valid hex")?;
    if bytes.len() != 32 {
        bail!(
            "PSK must be 64 hex characters (32 bytes), got {} characters",
            trimmed.len()
        );
    }
    let mut psk = [0u8; 32];
    psk.copy_from_slice(&bytes);
    Ok(psk)
}

/// Reads a PSK file: 64 hex characters (trailing whitespace allowed) or
/// exactly 32 raw bytes. The temporary buffer is wiped before returning.
pub fn load_psk_file(path: &Path) -> Result<[u8; 32]> {
    let raw =
        std::fs::read(path).with_context(|| format!("cannot read PSK file {}", path.display()))?;
    let mut buf = raw;
    let mut len = buf.len();
    while len > 0 && matches!(buf[len - 1], b'\n' | b'\r' | b' ' | b'\t') {
        len -= 1;
    }
    buf.truncate(len);
    let result = if buf.len() == 64 {
        let text = std::str::from_utf8(&buf).context("PSK file is not valid UTF-8 hex")?;
        parse_psk_hex(text)
    } else if buf.len() == 32 {
        let mut psk = [0u8; 32];
        psk.copy_from_slice(&buf);
        Ok(psk)
    } else {
        Err(anyhow!(
            "PSK file {} must contain 64 hex characters or 32 raw bytes (got {} bytes after trimming)",
            path.display(),
            buf.len()
        ))
    };
    buf.fill(0);
    result
}

/// Parses `wifihid://host:port/?psk=<64 hex>[&bus=virtual|usb]`.
pub fn parse_uri(uri: &str) -> Result<ConnectTarget> {
    let text = uri.trim();
    let rest = text
        .strip_prefix(URI_SCHEME)
        .ok_or_else(|| anyhow!("URI must start with '{URI_SCHEME}'"))?;

    // Query first, then authority: everything up to the first '/' is host:port.
    // Both "/?psk=..." and "?psk=..." (no slash) are accepted.
    let (before_query, query) = match rest.find('?') {
        Some(idx) => (&rest[..idx], &rest[idx + 1..]),
        None => (rest, ""),
    };
    let authority = before_query.split('/').next().unwrap_or("");
    let (host, port_text) = authority
        .rsplit_once(':')
        .ok_or_else(|| anyhow!("URI authority must be host:port (got '{authority}')"))?;
    if host.is_empty() {
        bail!("URI host is empty");
    }
    let port: u16 = port_text
        .parse()
        .map_err(|_| anyhow!("invalid port '{port_text}' in URI"))?;
    if port == 0 {
        bail!("port must be 1..65535");
    }

    let mut psk: Option<[u8; 32]> = None;
    let mut bus = BusMode::Virtual;
    let mut encrypt = false;
    for pair in query.split('&').filter(|p| !p.is_empty()) {
        let (key, value) = match pair.split_once('=') {
            Some(kv) => kv,
            None => continue,
        };
        match key {
            "psk" => {
                if psk.is_some() {
                    bail!("URI contains more than one psk parameter");
                }
                psk = Some(parse_psk_hex(value).context("invalid psk parameter in URI")?);
            }
            "bus" => {
                bus = match value {
                    "virtual" | "" => BusMode::Virtual,
                    "usb" => BusMode::Usb,
                    other => bail!("unknown bus '{other}' (expected virtual or usb)"),
                };
            }
            "enc" => {
                encrypt = match value {
                    "1" | "true" | "yes" => true,
                    "0" | "false" | "no" | "" => false,
                    other => bail!("invalid enc value '{other}' (expected 1 or 0)"),
                };
            }
            _ => { /* forward compatible: ignore unknown parameters */ }
        }
    }

    let psk = psk.ok_or_else(|| anyhow!("URI has no psk parameter"))?;
    ConnectTarget::from_parts(host, port, psk, bus, encrypt)
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEX: &str = "8caef77b33876261451d441d2dafbda4d00e06def261196ce993e6ce7fe00df1";

    #[test]
    fn round_trip_uri() {
        let uri = format!("wifihid://192.168.2.125:37650/?psk={HEX}&bus=virtual");
        let t = parse_uri(&uri).unwrap();
        assert_eq!(t.host, "192.168.2.125");
        assert_eq!(t.port, 37650);
        assert_eq!(t.bus, BusMode::Virtual);
        assert_eq!(hex_encode(&t.psk), HEX);
        assert_eq!(t.uri(), uri);
        assert!(
            !format!("{t:?}").contains(HEX),
            "Debug must not leak the PSK"
        );
    }

    #[test]
    fn parses_usb_bus_and_optional_parts() {
        let uri = format!("wifihid://192.168.2.125:37650/?psk={HEX}&bus=usb");
        assert_eq!(parse_uri(&uri).unwrap().bus, BusMode::Usb);

        // bus is optional (defaults to virtual), trailing slash / slash before ? are optional.
        let no_bus = format!("wifihid://10.0.0.5:1234?psk={HEX}");
        let t = parse_uri(&no_bus).unwrap();
        assert_eq!(
            (t.host.as_str(), t.port, t.bus),
            ("10.0.0.5", 1234, BusMode::Virtual)
        );

        // Unknown parameters are ignored, uppercase hex is accepted.
        let extra = format!(
            "wifihid://10.0.0.5:1234/?foo=1&psk={}&bus=virtual&bar=2",
            HEX.to_uppercase()
        );
        assert_eq!(parse_uri(&extra).unwrap().port, 1234);
        // Query order does not matter.
        let swapped = format!("wifihid://10.0.0.5:1234/?bus=usb&psk={HEX}");
        assert_eq!(parse_uri(&swapped).unwrap().bus, BusMode::Usb);

        // Optional encrypted transport flag: enc=1 (default off, plaintext v1).
        let plain = parse_uri(&format!("wifihid://10.0.0.5:1234/?psk={HEX}&bus=virtual")).unwrap();
        assert!(!plain.encrypt);
        let enc = format!("wifihid://10.0.0.5:1234/?psk={HEX}&bus=virtual&enc=1");
        let t = parse_uri(&enc).unwrap();
        assert!(t.encrypt);
        assert_eq!(t.uri(), enc);
        assert!(
            parse_uri(&format!("wifihid://10.0.0.5:1234/?psk={HEX}&enc=true"))
                .unwrap()
                .encrypt
        );
        assert!(
            !parse_uri(&format!("wifihid://10.0.0.5:1234/?psk={HEX}&enc=0"))
                .unwrap()
                .encrypt
        );
        assert!(parse_uri(&format!("wifihid://10.0.0.5:1234/?psk={HEX}&enc=maybe")).is_err());
    }

    #[test]
    fn rejects_bad_uris() {
        assert!(parse_uri("http://192.168.2.125:37650/?psk=x").is_err());
        assert!(parse_uri("wifihid://192.168.2.125/?psk=".to_string().as_str()).is_err());
        assert!(parse_uri(&format!("wifihid://192.168.2.125/?psk={HEX}")).is_err()); // no port
        assert!(parse_uri(&format!("wifihid://192.168.2.125:99999/?psk={HEX}")).is_err()); // port overflow
        assert!(parse_uri(&format!("wifihid://192.168.2.125:0/?psk={HEX}")).is_err());
        assert!(parse_uri("wifihid://192.168.2.125:37650/?bus=virtual").is_err()); // no psk
        assert!(parse_uri(&format!(
            "wifihid://192.168.2.125:37650/?psk={}",
            &HEX[..62]
        ))
        .is_err()); // short psk
        assert!(parse_uri(&format!("wifihid://192.168.2.125:37650/?psk={HEX}00")).is_err()); // long psk
        assert!(parse_uri(&format!(
            "wifihid://192.168.2.125:37650/?psk={}zz",
            &HEX[..62]
        ))
        .is_err()); // bad hex
        assert!(parse_uri(&format!("wifihid://192.168.2.125:37650/?psk={HEX}&bus=ps2")).is_err());
        assert!(parse_uri(&format!("wifihid://:37650/?psk={HEX}")).is_err());
    }

    #[test]
    fn psk_hex_and_hex_helpers() {
        let psk = parse_psk_hex(&format!("  {HEX}\n")).unwrap();
        assert_eq!(hex_encode(&psk), HEX);
        assert_eq!(hex_decode("00ff10").unwrap(), vec![0x00, 0xff, 0x10]);
        assert!(hex_decode("0").is_err());
        assert!(hex_decode("zz").is_err());
        assert!(parse_psk_hex("00").is_err());
    }

    #[test]
    fn psk_file_accepts_hex_or_raw_bytes() {
        let dir = std::env::temp_dir().join(format!("wifihid-uri-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let hex_path = dir.join("hex.psk");
        std::fs::write(&hex_path, format!("{HEX}\r\n")).unwrap();
        assert_eq!(hex_encode(&load_psk_file(&hex_path).unwrap()), HEX);

        let raw_path = dir.join("raw.psk");
        let raw: Vec<u8> = (0u8..32).collect();
        std::fs::write(&raw_path, &raw).unwrap();
        assert_eq!(&load_psk_file(&raw_path).unwrap()[..], &raw[..]);

        let bad_path = dir.join("bad.psk");
        std::fs::write(&bad_path, "not a key").unwrap();
        assert!(load_psk_file(&bad_path).is_err());
        assert!(load_psk_file(&dir.join("missing.psk")).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
