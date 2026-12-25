//! Target -> ESP host-switch intent (UDP 37653).
//!
//! The PC target learns the controller's LAN address from its accepted TCP
//! session. Edge switching / tray actions therefore do not need a Wire Protocol
//! change (old phones and ESP builds stay compatible): they send a small
//! HMAC-SHA256 signed UDP datagram that only the ESP listens for.
//!
//! Datagram (44 bytes, little-endian), mirrored by `esp/src/core/wh_switch.c`:
//!   0..1   magic "WS" (0x57 0x53)
//!   2      version 0x01 (delta) or 0x02 (cursor position sample)
//!   3      v1: delta int8 (+1 next / -1 previous); v2: pos u8 (0..255)
//!   4..11  timestamp u64 LE (ms since UNIX epoch, set by the PC)
//!   12..43 HMAC-SHA256(host PSK, bytes 0..11)

use hmac::{Hmac, Mac};
use sha2::Sha256;

pub const PORT: u16 = 37653;
pub const VERSION: u8 = 0x01;
pub const VERSION_POS: u8 = 0x02;
pub const HEADER_LEN: usize = 12;
pub const DGRAM_LEN: usize = HEADER_LEN + 32;

type HmacSha256 = Hmac<Sha256>;

fn hmac_sha256(key: &[u8], data: &[u8]) -> [u8; 32] {
    let mut mac = <HmacSha256 as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    let out = mac.finalize().into_bytes();
    let mut result = [0u8; 32];
    result.copy_from_slice(&out);
    result
}

/// Builds one switch-intent datagram. `delta` must be +1 or -1.
pub fn build(psk: &[u8; 32], ts_ms: u64, delta: i8) -> Option<[u8; DGRAM_LEN]> {
    if delta != 1 && delta != -1 {
        return None;
    }
    let mut dgram = [0u8; DGRAM_LEN];
    dgram[0] = 0x57; // 'W'
    dgram[1] = 0x53; // 'S'
    dgram[2] = VERSION;
    dgram[3] = delta as u8;
    dgram[4..12].copy_from_slice(&ts_ms.to_le_bytes());
    let mac = hmac_sha256(psk, &dgram[..HEADER_LEN]);
    dgram[HEADER_LEN..].copy_from_slice(&mac);
    Some(dgram)
}

/// Builds one cursor-position sample (version 0x02). `pos` is the normalized
/// cursor X over the virtual desktop (0..255).
pub fn build_pos(psk: &[u8; 32], ts_ms: u64, pos: u8) -> [u8; DGRAM_LEN] {
    let mut dgram = [0u8; DGRAM_LEN];
    dgram[0] = 0x57; // 'W'
    dgram[1] = 0x53; // 'S'
    dgram[2] = VERSION_POS;
    dgram[3] = pos;
    dgram[4..12].copy_from_slice(&ts_ms.to_le_bytes());
    let mac = hmac_sha256(psk, &dgram[..HEADER_LEN]);
    dgram[HEADER_LEN..].copy_from_slice(&mac);
    dgram
}

/// Extracts the host part of a `Wire` session peer (`ip:port`).
pub fn peer_ip(peer: &str) -> Option<&str> {
    peer.rsplit_once(':')
        .map(|(ip, _)| ip)
        .filter(|ip| !ip.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn test_psk() -> [u8; 32] {
        let mut psk = [0u8; 32];
        for (i, b) in psk.iter_mut().enumerate() {
            *b = i as u8;
        }
        psk
    }

    #[test]
    fn intent_matches_the_c_implementation_vector() {
        let dgram = build(&test_psk(), 1_700_000_000_123, 1).unwrap();
        assert_eq!(dgram.len(), DGRAM_LEN);
        assert_eq!(&dgram[..4], &[0x57, 0x53, 1, 1]);
        let mut hex = String::new();
        for b in &dgram[HEADER_LEN..] {
            hex.push_str(&format!("{b:02x}"));
        }
        assert_eq!(
            hex,
            "356d9eb5f798eaa7ca57cc350ad03cf6c5b2ccb9b49cb91170a3fc51f4764403"
        );
    }

    #[test]
    fn previous_delta_is_signed() {
        let dgram = build(&test_psk(), 1_700_000_000_123, -1).unwrap();
        assert_eq!(dgram[3], 0xFF);
    }

    #[test]
    fn position_sample_matches_the_c_implementation_vector() {
        let dgram = build_pos(&test_psk(), 1_700_000_000_123, 128);
        assert_eq!(dgram.len(), DGRAM_LEN);
        assert_eq!(&dgram[..4], &[0x57, 0x53, 2, 128]);
        let mut hex = String::new();
        for b in &dgram[HEADER_LEN..] {
            hex.push_str(&format!("{b:02x}"));
        }
        assert_eq!(
            hex,
            "99d0c9c1af749fe6806f63092e919663192990e4e34f9536b7b0eea780a2c7de"
        );
    }

    #[test]
    fn invalid_delta_is_rejected() {
        assert!(build(&test_psk(), 1, 0).is_none());
        assert!(build(&test_psk(), 1, 2).is_none());
    }

    #[test]
    fn peer_ip_splits_host_and_port() {
        assert_eq!(peer_ip("192.168.2.244:50340"), Some("192.168.2.244"));
        assert_eq!(peer_ip("10.0.0.5:37650"), Some("10.0.0.5"));
        assert_eq!(peer_ip("no-port"), None);
    }
}
