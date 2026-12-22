//! Optional encrypted transport for Wire Protocol v1 (Phase 6).
//!
//! Mirrors native/src/crypto.c and the Python crypto probe:
//!   PRK    = HMAC-SHA256(PSK, "wifihid/v1/session-key" || auth_nonce)
//!   c2s    = HMAC-SHA256(PRK, "c2s" || 0x01)
//!   s2c    = HMAC-SHA256(PRK, "s2c" || 0x01)
//!
//! Records (both directions, after CRYPTO_REQUEST / CRYPTO_ACCEPT):
//!   Magic(2) | Version(0x81) | Type(0x7F) | Length(u16 LE) | Seq(u64 LE) |
//!   Ciphertext | Tag(16)
//!   Length = 8 + ciphertext_len + 16, AAD = first 14 header bytes,
//!   nonce = 0x00000000 || Seq(u64 LE), plaintext = exactly one v1 frame.

use anyhow::{anyhow, bail, Result};
use chacha20poly1305::aead::{Aead, KeyInit, Payload};
use chacha20poly1305::{ChaCha20Poly1305, Key, Nonce};
use hmac::{Hmac, Mac};
use sha2::Sha256;

use crate::protocol::{
    msg, ENCRYPTED_HEADER_LEN, ENCRYPTED_MAX_RECORD, ENCRYPTED_MIN_RECORD, HEADER_LEN, MAGIC,
    MAX_FRAME, TAG_LEN, VERSION_ENCRYPTED,
};

type HmacSha256 = Hmac<Sha256>;

/// Per-session transport keys. The PSK itself never encrypts data directly.
#[derive(Clone)]
pub struct SessionKeys {
    /// client -> server (used by the writer task of the client)
    pub c2s: [u8; 32],
    /// server -> client (used by the reader task of the client)
    pub s2c: [u8; 32],
}

impl Drop for SessionKeys {
    fn drop(&mut self) {
        self.c2s.fill(0);
        self.s2c.fill(0);
    }
}

fn hmac_sha256(key: &[u8], data: &[u8]) -> [u8; 32] {
    let mut mac = <HmacSha256 as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    let out = mac.finalize().into_bytes();
    let mut result = [0u8; 32];
    result.copy_from_slice(&out);
    result
}

/// Must match crypto_derive_session_keys() in native/src/crypto.c.
pub fn derive_session_keys(psk: &[u8; 32], auth_nonce: &[u8; 32]) -> SessionKeys {
    let mut prk_input = Vec::with_capacity(23 + 32);
    prk_input.extend_from_slice(b"wifihid/v1/session-key");
    prk_input.extend_from_slice(auth_nonce);
    let prk = hmac_sha256(psk, &prk_input);
    let c2s = hmac_sha256(&prk, b"c2s\x01");
    let s2c = hmac_sha256(&prk, b"s2c\x01");
    SessionKeys { c2s, s2c }
}

fn nonce_from_seq(seq: u64) -> [u8; 12] {
    let mut nonce = [0u8; 12];
    nonce[4..12].copy_from_slice(&seq.to_le_bytes());
    nonce
}

/// Wraps one complete v1 frame into an encrypted record.
pub fn seal_record(key: &[u8; 32], seq: u64, inner_frame: &[u8]) -> Result<Vec<u8>> {
    if inner_frame.len() < HEADER_LEN || inner_frame.len() > MAX_FRAME {
        bail!("inner frame length {} out of range", inner_frame.len());
    }
    let body = 8 + inner_frame.len() + TAG_LEN;
    let mut record = Vec::with_capacity(ENCRYPTED_HEADER_LEN + inner_frame.len() + TAG_LEN);
    record.extend_from_slice(&MAGIC);
    record.push(VERSION_ENCRYPTED);
    record.push(msg::ENCRYPTED);
    record.extend_from_slice(&(body as u16).to_le_bytes());
    record.extend_from_slice(&seq.to_le_bytes());
    debug_assert_eq!(record.len(), ENCRYPTED_HEADER_LEN);

    let header: [u8; ENCRYPTED_HEADER_LEN] = record[..ENCRYPTED_HEADER_LEN]
        .try_into()
        .expect("header length checked above");
    let nonce = nonce_from_seq(seq);
    let cipher = ChaCha20Poly1305::new(Key::from_slice(key));
    let sealed = cipher
        .encrypt(
            Nonce::from_slice(&nonce),
            Payload {
                msg: inner_frame,
                aad: &header,
            },
        )
        .map_err(|_| anyhow!("AEAD encryption failed"))?;
    record.extend_from_slice(&sealed); // ciphertext || tag
    Ok(record)
}

/// Incrementally validates an encrypted record header from the bytes received
/// so far. `Ok(None)` = more bytes needed; `Ok(Some(total))` = complete record
/// length known; `Err` = the stream is not a valid encrypted record stream
/// (plaintext frame, bad magic/version/type/length).
pub fn record_total_len(buf: &[u8]) -> Result<Option<usize>> {
    if !buf.is_empty() && buf[0] != MAGIC[0] {
        bail!("non-record byte in encrypted session");
    }
    if buf.len() >= 2 && buf[1] != MAGIC[1] {
        bail!("bad record magic in encrypted session");
    }
    if buf.len() >= 3 && buf[2] != VERSION_ENCRYPTED {
        bail!("plaintext frame rejected in encrypted session");
    }
    if buf.len() >= 4 && buf[3] != msg::ENCRYPTED {
        bail!("unexpected record type in encrypted session");
    }
    if buf.len() < HEADER_LEN {
        return Ok(None);
    }
    let body = u16::from_le_bytes([buf[4], buf[5]]) as usize;
    if body < 8 + HEADER_LEN + TAG_LEN || body > 8 + MAX_FRAME + TAG_LEN {
        bail!("bad encrypted record length {body}");
    }
    debug_assert!(HEADER_LEN + body <= ENCRYPTED_MAX_RECORD);
    debug_assert!(HEADER_LEN + body >= ENCRYPTED_MIN_RECORD);
    // The Length field counts everything after the 6-byte common header.
    Ok(Some(HEADER_LEN + body))
}

/// Authenticates and decrypts one complete record. Returns (seq, plaintext).
/// The caller must check `seq` against the next expected sequence number.
pub fn open_record(key: &[u8; 32], record: &[u8]) -> Result<(u64, Vec<u8>)> {
    let total = record_total_len(record)?.ok_or_else(|| anyhow!("truncated encrypted record"))?;
    if record.len() != total {
        bail!("encrypted record length mismatch");
    }
    let mut seq_bytes = [0u8; 8];
    seq_bytes.copy_from_slice(&record[6..14]);
    let seq = u64::from_le_bytes(seq_bytes);
    let header = &record[..ENCRYPTED_HEADER_LEN];
    let nonce = nonce_from_seq(seq);
    let cipher = ChaCha20Poly1305::new(Key::from_slice(key));
    let plain = cipher
        .decrypt(
            Nonce::from_slice(&nonce),
            Payload {
                msg: &record[ENCRYPTED_HEADER_LEN..],
                aad: header,
            },
        )
        .map_err(|_| anyhow!("encrypted record authentication failed"))?;
    Ok((seq, plain.to_vec()))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::protocol::{encode_frame, msg};

    fn hex(bytes: &[u8]) -> String {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }

    #[test]
    fn key_derivation_matches_native_and_python_vectors() {
        let psk: [u8; 32] = std::array::from_fn(|i| i as u8);
        let nonce: [u8; 32] = std::array::from_fn(|i| i as u8);
        let keys = derive_session_keys(&psk, &nonce);
        assert_eq!(
            hex(&keys.c2s),
            "58c0c25e54dc89006c42af719f42a1c75322cd6c2483caaf541f55a8d0ba9096"
        );
        assert_eq!(
            hex(&keys.s2c),
            "ef83ef30baf39c4ff91eb1f5552ad34e3a9b3e549aca910ba9cf48258f09522c"
        );
        assert_ne!(keys.c2s, keys.s2c);
        // Deterministic for the same inputs, different for another nonce.
        let again = derive_session_keys(&psk, &nonce);
        assert_eq!(keys.c2s, again.c2s);
        let mut nonce2 = nonce;
        nonce2[0] ^= 1;
        let other = derive_session_keys(&psk, &nonce2);
        assert_ne!(keys.c2s, other.c2s);
        assert_ne!(keys.s2c, other.s2c);
    }

    #[test]
    fn seal_open_roundtrip_and_sequence_binding() {
        let psk = [0x42u8; 32];
        let nonce = [0x24u8; 32];
        let keys = derive_session_keys(&psk, &nonce);
        let inner = encode_frame(msg::PING, &1234u64.to_le_bytes()).unwrap();

        let record = seal_record(&keys.c2s, 0, &inner).unwrap();
        assert_eq!(&record[..4], &[0x57, 0x4B, 0x81, 0x7F]);
        assert_eq!(
            u16::from_le_bytes([record[4], record[5]]) as usize,
            8 + inner.len() + 16
        );
        assert_eq!(u64::from_le_bytes(record[6..14].try_into().unwrap()), 0);
        assert_eq!(record.len(), ENCRYPTED_HEADER_LEN + inner.len() + TAG_LEN);
        assert_eq!(record_total_len(&record).unwrap(), Some(record.len()));

        let (seq, plain) = open_record(&keys.c2s, &record).unwrap();
        assert_eq!(seq, 0);
        assert_eq!(plain, inner);

        // The other direction's key must not open it, and ciphertext bytes must
        // not equal the plaintext.
        assert!(open_record(&keys.s2c, &record).is_err());
        assert_ne!(&record[14..14 + inner.len()], &inner[..]);

        // Sequence 7 is bound into both the header and the nonce.
        let record7 = seal_record(&keys.c2s, 7, &inner).unwrap();
        assert_eq!(u64::from_le_bytes(record7[6..14].try_into().unwrap()), 7);
        assert_ne!(&record[14..], &record7[14..]);
        assert_eq!(open_record(&keys.c2s, &record7).unwrap().0, 7);
        // Opening a seq-7 record under seq-0 header bytes must fail.
        let mut swapped = record7.clone();
        swapped[6..14].copy_from_slice(&0u64.to_le_bytes());
        assert!(open_record(&keys.c2s, &swapped).is_err());
    }

    #[test]
    fn tampering_is_detected() {
        let psk = [7u8; 32];
        let keys = derive_session_keys(&psk, &[9u8; 32]);
        let inner = encode_frame(msg::KBD_REPORT, &[0x02, 0, 0x04, 0, 0, 0, 0, 0]).unwrap();
        let record = seal_record(&keys.s2c, 3, &inner).unwrap();

        // Flip a ciphertext byte.
        let mut bad = record.clone();
        bad[ENCRYPTED_HEADER_LEN + 2] ^= 0x01;
        assert!(open_record(&keys.s2c, &bad).is_err());
        // Flip a tag byte.
        let mut bad = record.clone();
        let last = bad.len() - 1;
        bad[last] ^= 0x80;
        assert!(open_record(&keys.s2c, &bad).is_err());
        // Modify the header (AAD): sequence number.
        let mut bad = record.clone();
        bad[6] ^= 0x01;
        assert!(open_record(&keys.s2c, &bad).is_err());
        // Truncated record.
        assert!(open_record(&keys.s2c, &record[..record.len() - 1]).is_err());
    }

    #[test]
    fn header_validation_rejects_plaintext_and_bad_lengths() {
        // A plaintext v1 frame (e.g. PING) after CRYPTO_ACCEPT is rejected.
        let plain = encode_frame(msg::PING, &0u64.to_le_bytes()).unwrap();
        assert!(record_total_len(&plain).is_err());
        assert!(record_total_len(&[0x57]).unwrap().is_none());
        assert!(record_total_len(&[0x57, 0x4B]).unwrap().is_none());
        assert!(record_total_len(&[0x57, 0x4B, 0x81]).unwrap().is_none());
        assert!(record_total_len(&[0x57, 0x4B, 0x81, 0x7F, 0x1E])
            .unwrap()
            .is_none());
        // body too small / too large
        assert!(record_total_len(&[0x57, 0x4B, 0x81, 0x7F, 0x1D, 0x00]).is_err());
        assert!(record_total_len(&[0x57, 0x4B, 0x81, 0x7F, 0xFF, 0x00]).is_err());
        let mut good = vec![0x57, 0x4B, 0x81, 0x7F];
        good.extend_from_slice(&(8 + 6 + 16u16).to_le_bytes());
        assert_eq!(record_total_len(&good).unwrap(), Some(HEADER_LEN + 30));
        assert_eq!(MAX_FRAME, 70);
        assert_eq!(ENCRYPTED_MAX_RECORD, 100);
        // Different message types produce different ciphertexts for the same seq.
        let keys = derive_session_keys(&[1u8; 32], &[2u8; 32]);
        let a = seal_record(
            &keys.c2s,
            0,
            &encode_frame(msg::PONG, &1u64.to_le_bytes()).unwrap(),
        )
        .unwrap();
        let b = seal_record(
            &keys.c2s,
            0,
            &encode_frame(msg::PONG, &2u64.to_le_bytes()).unwrap(),
        )
        .unwrap();
        assert_ne!(a, b);
    }
}
