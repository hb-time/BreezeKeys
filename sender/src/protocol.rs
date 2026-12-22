//! Wire Protocol v1 framing (TCP, little-endian), see docs/protocol-v1.md.
//!
//! Header (6 bytes): Magic(0x57 0x4B) | Version(0x01) | Type(1B) |
//! Length(uint16 LE) | Payload. Every message type has a fixed payload size;
//! unknown types or mismatched lengths are protocol errors (fail closed).

pub const MAGIC: [u8; 2] = [0x57, 0x4B];
pub const VERSION: u8 = 0x01;
pub const HEADER_LEN: usize = 6;
pub const MAX_PAYLOAD: usize = 64;
pub const MAX_FRAME: usize = HEADER_LEN + MAX_PAYLOAD;

pub mod msg {
    pub const AUTH_CHALLENGE: u8 = 0x01;
    pub const AUTH_RESPONSE: u8 = 0x02;
    pub const AUTH_RESULT: u8 = 0x03;
    pub const DEV_CONFIG: u8 = 0x04;
    /// Optional encrypted transport negotiation (Phase 6): C -> S, 1 byte mode.
    pub const CRYPTO_REQUEST: u8 = 0x05;
    /// S -> C, 1 byte mode; the last plaintext frame before the record layer.
    pub const CRYPTO_ACCEPT: u8 = 0x06;
    pub const KBD_REPORT: u8 = 0x10;
    pub const KBD_LED: u8 = 0x11;
    pub const MOUSE_REPORT: u8 = 0x20;
    pub const PING: u8 = 0xFE;
    pub const PONG: u8 = 0xFF;
    /// Encrypted record type (only valid together with VERSION_ENCRYPTED).
    pub const ENCRYPTED: u8 = 0x7F;
}

/* Optional encrypted record layer (see docs/protocol-v1.md):
 *   Magic(2) | Version(0x81) | Type(0x7F) | Length(u16 LE) | Seq(u64 LE) |
 *   Ciphertext | Tag(16)
 * Length = 8 + ciphertext_len + 16, AAD = first 14 header bytes,
 * nonce = 0x00000000 || Seq(u64 LE), plaintext = exactly one v1 frame. */
pub const VERSION_ENCRYPTED: u8 = 0x81;
pub const CRYPTO_MODE_CHACHA20_POLY1305: u8 = 0x01;
pub const ENCRYPTED_HEADER_LEN: usize = 14;
pub const TAG_LEN: usize = 16;
pub const ENCRYPTED_MIN_RECORD: usize = ENCRYPTED_HEADER_LEN + HEADER_LEN + TAG_LEN;
pub const ENCRYPTED_MAX_RECORD: usize = ENCRYPTED_HEADER_LEN + MAX_FRAME + TAG_LEN;

pub const AUTH_OK: u8 = 0x00;
#[allow(dead_code)]
pub const AUTH_FAIL: u8 = 0x01;

pub const CONFIG_KEYBOARD: u8 = 0x01;
pub const CONFIG_MOUSE: u8 = 0x02;
#[allow(dead_code)]
pub const CONFIG_MASK: u8 = 0x03;

pub const PSK_LEN: usize = 32;
pub const NONCE_LEN: usize = 32;
pub const HMAC_LEN: usize = 32;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ProtocolError {
    UnknownType(u8),
    LengthMismatch {
        msg_type: u8,
        expected: usize,
        got: usize,
    },
    BadMagic([u8; 2]),
    BadVersion(u8),
    #[allow(dead_code)]
    BufferOverflow,
    #[allow(dead_code)]
    Truncated,
}

impl std::fmt::Display for ProtocolError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProtocolError::UnknownType(t) => write!(f, "unknown message type 0x{t:02x}"),
            ProtocolError::LengthMismatch {
                msg_type,
                expected,
                got,
            } => write!(
                f,
                "type 0x{msg_type:02x} needs a {expected}-byte payload, got {got}"
            ),
            ProtocolError::BadMagic(m) => {
                write!(f, "bad frame magic {:02x} {:02x}", m[0], m[1])
            }
            ProtocolError::BadVersion(v) => write!(f, "unsupported protocol version 0x{v:02x}"),
            ProtocolError::BufferOverflow => write!(f, "frame parser buffer overflow"),
            ProtocolError::Truncated => write!(f, "truncated frame"),
        }
    }
}

impl std::error::Error for ProtocolError {}

/// Fixed payload length for a known message type.
pub fn expected_len(msg_type: u8) -> Option<usize> {
    match msg_type {
        msg::AUTH_CHALLENGE => Some(NONCE_LEN),
        msg::AUTH_RESPONSE => Some(HMAC_LEN),
        msg::AUTH_RESULT => Some(1),
        msg::DEV_CONFIG => Some(1),
        msg::CRYPTO_REQUEST => Some(1),
        msg::CRYPTO_ACCEPT => Some(1),
        msg::KBD_REPORT => Some(8),
        msg::KBD_LED => Some(1),
        msg::MOUSE_REPORT => Some(7),
        msg::PING => Some(8),
        msg::PONG => Some(8),
        _ => None,
    }
}

pub fn type_name(msg_type: u8) -> &'static str {
    match msg_type {
        msg::AUTH_CHALLENGE => "AUTH_CHALLENGE",
        msg::AUTH_RESPONSE => "AUTH_RESPONSE",
        msg::AUTH_RESULT => "AUTH_RESULT",
        msg::DEV_CONFIG => "DEV_CONFIG",
        msg::CRYPTO_REQUEST => "CRYPTO_REQUEST",
        msg::CRYPTO_ACCEPT => "CRYPTO_ACCEPT",
        msg::KBD_REPORT => "KBD_REPORT",
        msg::KBD_LED => "KBD_LED",
        msg::MOUSE_REPORT => "MOUSE_REPORT",
        msg::PING => "PING",
        msg::PONG => "PONG",
        _ => "UNKNOWN",
    }
}

/// Encodes one complete frame. Fails if the type is unknown or the payload
/// length does not match the fixed size for that type.
pub fn encode_frame(msg_type: u8, payload: &[u8]) -> Result<Vec<u8>, ProtocolError> {
    let expected = expected_len(msg_type).ok_or(ProtocolError::UnknownType(msg_type))?;
    if payload.len() != expected {
        return Err(ProtocolError::LengthMismatch {
            msg_type,
            expected,
            got: payload.len(),
        });
    }
    let mut out = Vec::with_capacity(HEADER_LEN + payload.len());
    out.extend_from_slice(&MAGIC);
    out.push(VERSION);
    out.push(msg_type);
    out.extend_from_slice(&(payload.len() as u16).to_le_bytes());
    out.extend_from_slice(payload);
    Ok(out)
}

/// Incremental frame parser for the reader side.
#[derive(Debug, Default)]
pub struct FrameParser {
    buf: Vec<u8>,
}

impl FrameParser {
    pub fn new() -> Self {
        Self {
            buf: Vec::with_capacity(MAX_FRAME),
        }
    }

    /// True when no partially received frame bytes are buffered.
    pub fn is_empty(&self) -> bool {
        self.buf.is_empty()
    }

    /// Appends bytes and returns every complete frame now available.
    /// Bytes are validated as soon as enough of the header has arrived.
    pub fn feed(&mut self, data: &[u8]) -> Result<Vec<(u8, Vec<u8>)>, ProtocolError> {
        let mut frames = Vec::new();
        for &byte in data {
            self.buf.push(byte);
            loop {
                match self.try_take()? {
                    Some(frame) => frames.push(frame),
                    None => break,
                }
            }
        }
        Ok(frames)
    }

    fn try_take(&mut self) -> Result<Option<(u8, Vec<u8>)>, ProtocolError> {
        let n = self.buf.len();
        if n >= 1 && self.buf[0] != MAGIC[0] {
            return Err(ProtocolError::BadMagic([
                self.buf[0],
                *self.buf.get(1).unwrap_or(&0),
            ]));
        }
        if n >= 2 && self.buf[1] != MAGIC[1] {
            return Err(ProtocolError::BadMagic([self.buf[0], self.buf[1]]));
        }
        if n >= 3 && self.buf[2] != VERSION {
            return Err(ProtocolError::BadVersion(self.buf[2]));
        }
        if n < 4 {
            return Ok(None);
        }
        let msg_type = self.buf[3];
        let expected = expected_len(msg_type).ok_or(ProtocolError::UnknownType(msg_type))?;
        if n < HEADER_LEN {
            return Ok(None);
        }
        let declared = u16::from_le_bytes([self.buf[4], self.buf[5]]) as usize;
        if declared != expected {
            return Err(ProtocolError::LengthMismatch {
                msg_type,
                expected,
                got: declared,
            });
        }
        let total = HEADER_LEN + declared;
        if n < total {
            return Ok(None);
        }
        let payload = self.buf[HEADER_LEN..total].to_vec();
        self.buf.drain(..total);
        Ok(Some((msg_type, payload)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_exact_wire_bytes() {
        let kbd = [0x02u8, 0x00, 0x12, 0, 0, 0, 0, 0];
        let frame = encode_frame(msg::KBD_REPORT, &kbd).unwrap();
        assert_eq!(
            frame,
            vec![0x57, 0x4B, 0x01, 0x10, 0x08, 0x00, 0x02, 0x00, 0x12, 0, 0, 0, 0, 0]
        );
        let ping = encode_frame(msg::PING, &0x0102030405060708u64.to_le_bytes()).unwrap();
        assert_eq!(&ping[..6], &[0x57, 0x4B, 0x01, 0xFE, 0x08, 0x00]);
        let mouse = encode_frame(msg::MOUSE_REPORT, &[0; 7]).unwrap();
        assert_eq!(&mouse[..6], &[0x57, 0x4B, 0x01, 0x20, 0x07, 0x00]);
        let challenge = encode_frame(msg::AUTH_CHALLENGE, &[0xAA; 32]).unwrap();
        assert_eq!(challenge.len(), 38);
        assert_eq!(&challenge[..6], &[0x57, 0x4B, 0x01, 0x01, 0x20, 0x00]);
    }

    #[test]
    fn rejects_wrong_lengths_and_unknown_types() {
        assert!(matches!(
            encode_frame(msg::KBD_REPORT, &[0; 7]),
            Err(ProtocolError::LengthMismatch {
                expected: 8,
                got: 7,
                ..
            })
        ));
        assert!(matches!(
            encode_frame(msg::DEV_CONFIG, &[0, 0]),
            Err(ProtocolError::LengthMismatch {
                expected: 1,
                got: 2,
                ..
            })
        ));
        assert!(matches!(
            encode_frame(msg::PING, &[0; 7]),
            Err(ProtocolError::LengthMismatch {
                expected: 8,
                got: 7,
                ..
            })
        ));
        assert_eq!(
            encode_frame(0x77, &[0]),
            Err(ProtocolError::UnknownType(0x77))
        );
        assert_eq!(
            encode_frame(0x00, &[]),
            Err(ProtocolError::UnknownType(0x00))
        );
    }

    #[test]
    fn parser_handles_byte_at_a_time_and_batched_frames() {
        let mut stream = Vec::new();
        stream.extend(encode_frame(msg::AUTH_CHALLENGE, &[7u8; 32]).unwrap());
        stream.extend(encode_frame(msg::AUTH_RESULT, &[AUTH_OK]).unwrap());
        stream.extend(encode_frame(msg::KBD_LED, &[0x02]).unwrap());
        stream.extend(encode_frame(msg::PONG, &42u64.to_le_bytes()).unwrap());
        let mut parser = FrameParser::new();
        let mut got = Vec::new();
        for &b in &stream {
            got.extend(parser.feed(&[b]).unwrap());
        }
        assert_eq!(got.len(), 4);
        assert_eq!(got[0].0, msg::AUTH_CHALLENGE);
        assert_eq!(got[0].1.len(), 32);
        assert_eq!(got[1], (msg::AUTH_RESULT, vec![AUTH_OK]));
        assert_eq!(got[2], (msg::KBD_LED, vec![0x02]));
        assert_eq!(got[3].1, 42u64.to_le_bytes().to_vec());

        let mut parser = FrameParser::new();
        let frames = parser.feed(&stream).unwrap();
        assert_eq!(frames.len(), 4);
        assert_eq!(frames[3].1, 42u64.to_le_bytes().to_vec());
    }

    #[test]
    fn parser_rejects_bad_bytes_as_early_as_possible() {
        let mut p = FrameParser::new();
        assert!(matches!(p.feed(&[0x00]), Err(ProtocolError::BadMagic(_))));
        let mut p = FrameParser::new();
        assert!(matches!(
            p.feed(&[0x57, 0x00]),
            Err(ProtocolError::BadMagic(_))
        ));
        let mut p = FrameParser::new();
        assert!(matches!(
            p.feed(&[0x57, 0x4B, 0x02]),
            Err(ProtocolError::BadVersion(2))
        ));
        let mut p = FrameParser::new();
        assert!(matches!(
            p.feed(&[0x57, 0x4B, 0x01, 0x77]),
            Err(ProtocolError::UnknownType(0x77))
        ));
        let mut p = FrameParser::new();
        assert!(matches!(
            p.feed(&[0x57, 0x4B, 0x01, msg::KBD_REPORT, 0x07, 0x00]),
            Err(ProtocolError::LengthMismatch {
                expected: 8,
                got: 7,
                ..
            })
        ));
        let mut p = FrameParser::new();
        assert!(matches!(
            p.feed(&[0x57, 0x4B, 0x01, msg::PING, 0xFF, 0xFF]),
            Err(ProtocolError::LengthMismatch {
                expected: 8,
                got: 65535,
                ..
            })
        ));
    }

    #[test]
    fn parser_waits_for_complete_frames_and_resyncs_only_on_frame_boundaries() {
        let mut p = FrameParser::new();
        let frame = encode_frame(msg::KBD_REPORT, &[0x02, 0, 0x04, 0, 0, 0, 0, 0]).unwrap();
        assert!(p.feed(&frame[..5]).unwrap().is_empty());
        assert!(p.feed(&frame[5..13]).unwrap().is_empty());
        let frames = p.feed(&frame[13..]).unwrap();
        assert_eq!(frames.len(), 1);
        assert_eq!(frames[0].0, msg::KBD_REPORT);
        assert_eq!(frames[0].1, vec![0x02, 0, 0x04, 0, 0, 0, 0, 0]);
        // Valid frame followed by garbage in the same chunk: the good frame is
        // returned before the error surfaces on the next byte.
        let mut p = FrameParser::new();
        let mut chunk = frame.clone();
        chunk.push(0x00);
        assert!(p.feed(&chunk).is_err());
    }
}
