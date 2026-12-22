//! Tokio TCP client for Wire Protocol v1.
//!
//! A reader task parses server frames into [`ServerEvent`] values, a writer
//! task drains an unbounded outbound queue, and PING heartbeats are queued by
//! a small timer task. `TCP_NODELAY` is enabled on the socket.
//!
//! Optional encrypted transport (Phase 6): after AUTH_RESULT(OK) the client
//! can send CRYPTO_REQUEST and wait for CRYPTO_ACCEPT; from then on the writer
//! task seals every frame into a ChaCha20-Poly1305 record and the reader task
//! authenticates/decrypts records with a strict sequence check.

use std::time::{Duration, SystemTime, UNIX_EPOCH};

use anyhow::{anyhow, bail, Context, Result};
use hmac::{Hmac, Mac};
use sha2::Sha256;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::tcp::{OwnedReadHalf, OwnedWriteHalf};
use tokio::net::TcpStream;
use tokio::sync::mpsc;
use tokio::task::JoinHandle;

use crate::crypto::{derive_session_keys, open_record, record_total_len, seal_record};
use crate::hid::{KbdReport, MouseReport};
use crate::protocol::{
    encode_frame, msg, FrameParser, AUTH_OK, CRYPTO_MODE_CHACHA20_POLY1305, HMAC_LEN, NONCE_LEN,
    PSK_LEN,
};

type HmacSha256 = Hmac<Sha256>;

const AUTH_WAIT: Duration = Duration::from_millis(2500);

/// Milliseconds since the UNIX epoch (wire format for PING/PONG).
pub fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Events produced by the server-side reader task.
pub enum ServerEvent {
    Challenge(Vec<u8>),
    AuthResult(u8),
    /// The server accepted the encrypted record layer (mode).
    CryptoAccept(u8),
    Pong(u64),
    Led(u8),
    Other(u8),
    Closed(Option<String>),
}

impl ServerEvent {
    pub fn kind(&self) -> &'static str {
        match self {
            ServerEvent::Challenge(_) => "AUTH_CHALLENGE",
            ServerEvent::AuthResult(_) => "AUTH_RESULT",
            ServerEvent::CryptoAccept(_) => "CRYPTO_ACCEPT",
            ServerEvent::Pong(_) => "PONG",
            ServerEvent::Led(_) => "KBD_LED",
            ServerEvent::Other(_) => "OTHER",
            ServerEvent::Closed(_) => "CLOSED",
        }
    }
}

enum Outbound {
    Frame(u8, Vec<u8>),
    /// Switches the writer task to the encrypted record layer (c2s key).
    EnableCrypto([u8; 32]),
    Close,
}

/// Cloneable handle used by the heartbeat task and the forwarding loop.
#[derive(Clone)]
pub struct Sender {
    out_tx: mpsc::UnboundedSender<Outbound>,
}

impl Sender {
    fn frame(&self, msg_type: u8, payload: &[u8]) -> Result<()> {
        // Validate locally so the writer task can never receive a bad frame.
        encode_frame(msg_type, payload)?;
        self.out_tx
            .send(Outbound::Frame(msg_type, payload.to_vec()))
            .map_err(|_| anyhow!("connection is closed"))
    }

    fn enable_crypto(&self, c2s_key: [u8; 32]) {
        let _ = self.out_tx.send(Outbound::EnableCrypto(c2s_key));
    }

    pub fn send_config(&self, config: u8) -> Result<()> {
        self.frame(msg::DEV_CONFIG, &[config])
    }

    pub fn send_kbd(&self, report: &KbdReport) -> Result<()> {
        self.frame(msg::KBD_REPORT, &report.to_bytes())
    }

    pub fn send_mouse(&self, report: &MouseReport) -> Result<()> {
        self.frame(msg::MOUSE_REPORT, &report.to_bytes())
    }

    pub fn send_ping(&self, timestamp_ms: u64) -> Result<()> {
        self.frame(msg::PING, &timestamp_ms.to_le_bytes())
    }

    /// Asks the writer task to flush and shut down the write half.
    pub fn close(&self) {
        let _ = self.out_tx.send(Outbound::Close);
    }
}

pub struct Client {
    sender: Sender,
    events: mpsc::UnboundedReceiver<ServerEvent>,
    psk: [u8; PSK_LEN],
}

impl Drop for Client {
    fn drop(&mut self) {
        self.psk.fill(0);
    }
}

impl Client {
    pub async fn connect(host: &str, port: u16, psk: [u8; PSK_LEN], encrypt: bool) -> Result<Self> {
        let stream = TcpStream::connect((host, port))
            .await
            .with_context(|| format!("cannot connect to {host}:{port}"))?;
        // Low-latency red line: never wait for Nagle coalescing.
        stream
            .set_nodelay(true)
            .context("setsockopt(TCP_NODELAY) failed")?;
        let (mut read_half, write_half) = stream.into_split();

        let (out_tx, mut out_rx) = mpsc::unbounded_channel::<Outbound>();
        let (ev_tx, ev_rx) = mpsc::unbounded_channel::<ServerEvent>();

        tokio::spawn(async move {
            writer_task(write_half, &mut out_rx).await;
        });
        // The reader owns its own PSK copy so it can derive the s2c key the
        // moment CRYPTO_ACCEPT arrives (the client may enable encryption).
        let _ = encrypt;
        tokio::spawn(async move {
            reader_task(&mut read_half, ev_tx, psk).await;
        });

        Ok(Self {
            sender: Sender { out_tx },
            events: ev_rx,
            psk,
        })
    }

    pub fn sender(&self) -> Sender {
        self.sender.clone()
    }

    /// Next event from the reader task; None once the connection is gone.
    pub async fn next_event(&mut self) -> Option<ServerEvent> {
        self.events.recv().await
    }

    /// Waits for the nonce, answers with HMAC-SHA256(PSK, nonce), checks
    /// AUTH_RESULT and, when `encrypt` is set, negotiates the encrypted record
    /// layer (CRYPTO_REQUEST -> CRYPTO_ACCEPT -> per-session ChaCha20-Poly1305
    /// keys derived from the PSK and the auth nonce). The local PSK copy is
    /// wiped afterwards.
    pub async fn authenticate(&mut self, encrypt: bool) -> Result<()> {
        let first = tokio::time::timeout(AUTH_WAIT, self.next_event())
            .await
            .map_err(|_| anyhow!("timed out waiting for AUTH_CHALLENGE"))?;
        let nonce: [u8; NONCE_LEN] = match first {
            Some(ServerEvent::Challenge(n)) if n.len() == NONCE_LEN => {
                let mut arr = [0u8; NONCE_LEN];
                arr.copy_from_slice(&n);
                arr
            }
            Some(ServerEvent::Closed(reason)) => {
                bail!(
                    "connection closed before authentication: {}",
                    reason.unwrap_or_default()
                )
            }
            Some(other) => bail!("expected AUTH_CHALLENGE, got {}", other.kind()),
            None => bail!("connection closed before authentication"),
        };

        let mut mac = HmacSha256::new_from_slice(&self.psk).context("HMAC-SHA256 init failed")?;
        mac.update(&nonce);
        let tag = mac.finalize().into_bytes();
        debug_assert_eq!(tag.len(), HMAC_LEN);
        self.sender.frame(msg::AUTH_RESPONSE, &tag)?;

        let result = tokio::time::timeout(AUTH_WAIT, self.next_event())
            .await
            .map_err(|_| anyhow!("timed out waiting for AUTH_RESULT"))?;
        match result {
            Some(ServerEvent::AuthResult(AUTH_OK)) => {
                if encrypt {
                    self.sender
                        .frame(msg::CRYPTO_REQUEST, &[CRYPTO_MODE_CHACHA20_POLY1305])?;
                    let deadline = tokio::time::Instant::now() + AUTH_WAIT;
                    loop {
                        let remaining =
                            deadline.saturating_duration_since(tokio::time::Instant::now());
                        if remaining.is_zero() {
                            bail!("timed out waiting for CRYPTO_ACCEPT");
                        }
                        match tokio::time::timeout(remaining, self.next_event()).await {
                            Err(_) => bail!("timed out waiting for CRYPTO_ACCEPT"),
                            Ok(None) => bail!("connection closed during encryption negotiation"),
                            Ok(Some(ServerEvent::CryptoAccept(mode))) => {
                                if mode != CRYPTO_MODE_CHACHA20_POLY1305 {
                                    bail!("server accepted unsupported crypto mode 0x{mode:02x}");
                                }
                                break;
                            }
                            Ok(Some(ServerEvent::Closed(reason))) => bail!(
                                "connection closed during encryption negotiation: {} \
                                 (server may be an older build without encryption support)",
                                reason.unwrap_or_default()
                            ),
                            Ok(Some(_)) => continue,
                        }
                    }
                    // The reader task already switched to the s2c key when it
                    // parsed CRYPTO_ACCEPT; hand the c2s key to the writer task.
                    let keys = derive_session_keys(&self.psk, &nonce);
                    self.sender.enable_crypto(keys.c2s);
                }
                self.psk.fill(0);
                Ok(())
            }
            Some(ServerEvent::AuthResult(code)) => {
                bail!(
                    "authentication failed (AUTH_RESULT=0x{code:02x}); wrong PSK or stale QR code?"
                )
            }
            Some(ServerEvent::Closed(reason)) => {
                bail!(
                    "connection closed during authentication: {}",
                    reason.unwrap_or_default()
                )
            }
            Some(other) => bail!("expected AUTH_RESULT, got {}", other.kind()),
            None => bail!("connection closed during authentication"),
        }
    }
}

async fn writer_task(write_half: OwnedWriteHalf, out_rx: &mut mpsc::UnboundedReceiver<Outbound>) {
    let mut write_half = write_half;
    let mut tx_key: Option<[u8; 32]> = None;
    let mut tx_seq: u64 = 0;

    while let Some(out) = out_rx.recv().await {
        match out {
            Outbound::EnableCrypto(key) => {
                tx_key = Some(key);
                tx_seq = 0;
            }
            Outbound::Frame(msg_type, payload) => match encode_frame(msg_type, &payload) {
                Ok(inner) => {
                    let bytes = match &tx_key {
                        Some(key) => match seal_record(key, tx_seq, &inner) {
                            Ok(record) => {
                                tx_seq += 1;
                                record
                            }
                            Err(_) => break,
                        },
                        None => inner,
                    };
                    if write_half.write_all(&bytes).await.is_err() {
                        break;
                    }
                }
                Err(_) => break, // frames are validated before queueing
            },
            Outbound::Close => {
                let _ = write_half.shutdown().await;
                break;
            }
        }
    }
    if let Some(mut key) = tx_key {
        key.fill(0);
    }
    // Dropping write_half closes the write direction of the socket.
}

fn plain_frame_to_event(msg_type: u8, payload: Vec<u8>) -> ServerEvent {
    match msg_type {
        msg::AUTH_CHALLENGE => ServerEvent::Challenge(payload),
        msg::AUTH_RESULT => ServerEvent::AuthResult(payload.first().copied().unwrap_or(0xFF)),
        msg::CRYPTO_ACCEPT => ServerEvent::CryptoAccept(payload.first().copied().unwrap_or(0xFF)),
        msg::PONG => {
            let mut ts = [0u8; 8];
            ts.copy_from_slice(&payload[..8]);
            ServerEvent::Pong(u64::from_le_bytes(ts))
        }
        msg::KBD_LED => ServerEvent::Led(payload[0] & 0x1F),
        other => ServerEvent::Other(other),
    }
}

/// Maps a decrypted inner frame to an event. Inner frames can only be server
/// events (PONG, KBD_LED); anything else is ignored by the caller.
fn inner_frame_to_event(msg_type: u8, payload: Vec<u8>) -> ServerEvent {
    match msg_type {
        msg::PONG => {
            let mut ts = [0u8; 8];
            ts.copy_from_slice(&payload[..8]);
            ServerEvent::Pong(u64::from_le_bytes(ts))
        }
        msg::KBD_LED => ServerEvent::Led(payload[0] & 0x1F),
        other => ServerEvent::Other(other),
    }
}

async fn reader_task(
    read_half: &mut OwnedReadHalf,
    ev_tx: mpsc::UnboundedSender<ServerEvent>,
    mut psk: [u8; PSK_LEN],
) {
    let mut parser = FrameParser::new();
    let mut buf = [0u8; 1024];
    let mut nonce: Option<[u8; NONCE_LEN]> = None;
    let mut rx_key = [0u8; 32];
    let mut rx_seq: u64 = 0;
    let mut encrypted = false;
    let mut rec_buf: Vec<u8> = Vec::with_capacity(256);

    'outer: loop {
        let n = match read_half.read(&mut buf).await {
            Ok(0) => {
                let _ = ev_tx.send(ServerEvent::Closed(Some(
                    "peer closed the connection (EOF)".into(),
                )));
                break;
            }
            Ok(n) => n,
            Err(e) => {
                let _ = ev_tx.send(ServerEvent::Closed(Some(format!("read error: {e}"))));
                break;
            }
        };

        if !encrypted {
            let frames = match parser.feed(&buf[..n]) {
                Ok(frames) => frames,
                Err(e) => {
                    let _ = ev_tx.send(ServerEvent::Closed(Some(format!(
                        "protocol error from server: {e}"
                    ))));
                    break;
                }
            };
            for (msg_type, payload) in frames {
                if msg_type == msg::AUTH_CHALLENGE && payload.len() == NONCE_LEN {
                    let mut arr = [0u8; NONCE_LEN];
                    arr.copy_from_slice(&payload);
                    nonce = Some(arr);
                    if ev_tx.send(ServerEvent::Challenge(payload)).is_err() {
                        return;
                    }
                    continue;
                }
                if msg_type == msg::CRYPTO_ACCEPT {
                    let mode = payload.first().copied().unwrap_or(0xFF);
                    if mode != CRYPTO_MODE_CHACHA20_POLY1305 {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(format!(
                            "server selected unsupported crypto mode 0x{mode:02x}"
                        ))));
                        break 'outer;
                    }
                    let Some(n) = nonce else {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(
                            "CRYPTO_ACCEPT before AUTH_CHALLENGE".into(),
                        )));
                        break 'outer;
                    };
                    let keys = derive_session_keys(&psk, &n);
                    rx_key = keys.s2c;
                    psk.fill(0);
                    encrypted = true;
                    rx_seq = 0;
                    rec_buf.clear();
                    if !parser.is_empty() {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(
                            "unexpected plaintext bytes after CRYPTO_ACCEPT".into(),
                        )));
                        break 'outer;
                    }
                    if ev_tx.send(ServerEvent::CryptoAccept(mode)).is_err() {
                        return;
                    }
                    continue;
                }
                if ev_tx.send(plain_frame_to_event(msg_type, payload)).is_err() {
                    return;
                }
            }
        } else {
            rec_buf.extend_from_slice(&buf[..n]);
            loop {
                let total = match record_total_len(&rec_buf) {
                    Ok(Some(total)) => total,
                    Ok(None) => break,
                    Err(e) => {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(format!(
                            "encrypted session error: {e}"
                        ))));
                        break 'outer;
                    }
                };
                if rec_buf.len() < total {
                    break;
                }
                let (seq, plain) = match open_record(&rx_key, &rec_buf[..total]) {
                    Ok(v) => v,
                    Err(e) => {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(format!(
                            "encrypted session error: {e}"
                        ))));
                        break 'outer;
                    }
                };
                rec_buf.drain(..total);
                if seq != rx_seq {
                    let _ = ev_tx.send(ServerEvent::Closed(Some(
                        "encrypted record sequence mismatch (replay or reorder)".into(),
                    )));
                    break 'outer;
                }
                rx_seq += 1;

                // The plaintext must be exactly one complete v1 frame.
                let mut inner = FrameParser::new();
                let event = match inner.feed(&plain) {
                    Ok(mut frames) if frames.len() == 1 && inner.is_empty() => {
                        let (msg_type, payload) = frames.remove(0);
                        inner_frame_to_event(msg_type, payload)
                    }
                    _ => {
                        let _ = ev_tx.send(ServerEvent::Closed(Some(
                            "malformed inner frame in encrypted record".into(),
                        )));
                        break 'outer;
                    }
                };
                if ev_tx.send(event).is_err() {
                    return;
                }
            }
        }
    }
    rx_key.fill(0);
}

/// Starts a task that queues one PING per interval (2 s by convention) and
/// returns its JoinHandle. An immediate PING is sent when the task starts.
pub fn spawn_heartbeat(sender: Sender, interval: Duration) -> JoinHandle<()> {
    tokio::spawn(async move {
        let mut ticker = tokio::time::interval_at(tokio::time::Instant::now() + interval, interval);
        ticker.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
        let _ = sender.send_ping(now_ms());
        loop {
            ticker.tick().await;
            if sender.send_ping(now_ms()).is_err() {
                break;
            }
        }
    })
}

/// Round-trip time statistics derived from echoed PING timestamps.
/// RTT resolution is 1 ms because the protocol carries millisecond stamps.
#[derive(Clone, Debug, Default)]
pub struct RttStats {
    pub count: u64,
    pub last_ms: f64,
    pub min_ms: f64,
    pub max_ms: f64,
    sum_ms: f64,
}

impl RttStats {
    pub fn record(&mut self, rtt_ms: f64) {
        let rtt_ms = rtt_ms.max(0.0);
        if self.count == 0 || rtt_ms < self.min_ms {
            self.min_ms = rtt_ms;
        }
        if self.count == 0 || rtt_ms > self.max_ms {
            self.max_ms = rtt_ms;
        }
        self.sum_ms += rtt_ms;
        self.count += 1;
        self.last_ms = rtt_ms;
    }

    pub fn avg_ms(&self) -> f64 {
        if self.count == 0 {
            0.0
        } else {
            self.sum_ms / self.count as f64
        }
    }

    pub fn summary(&self) -> String {
        if self.count == 0 {
            "no PONG yet".to_string()
        } else {
            format!(
                "n={} last={:.1}ms avg={:.1}ms min={:.1}ms max={:.1}ms",
                self.count,
                self.last_ms,
                self.avg_ms(),
                self.min_ms,
                self.max_ms
            )
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rtt_stats_track_min_avg_max_last() {
        let mut s = RttStats::default();
        assert_eq!(s.summary(), "no PONG yet");
        s.record(5.0);
        s.record(3.0);
        s.record(7.0);
        s.record(-2.0); // clock skew is clamped to zero
        assert_eq!(s.count, 4);
        assert_eq!(s.min_ms, 0.0);
        assert_eq!(s.max_ms, 7.0);
        assert_eq!(s.last_ms, 0.0);
        assert!((s.avg_ms() - 3.75).abs() < 1e-9);
        assert!(s.summary().contains("n=4"));
    }
}
