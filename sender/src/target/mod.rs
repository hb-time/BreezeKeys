//! Desktop target support shared by the Windows and Linux `serve` apps:
//! live status model, pairing QR helpers, tray icon rendering and platform UI
//! (Win32 tray + QR window on Windows, StatusNotifierItem/dbusmenu on Linux).
//!
//! The receiver (`receiver.rs`) updates [`TargetShared`] as connections come
//! and go; the platform UI implements [`TargetUi`] and renders the current
//! status in the system tray.

pub mod edge;
pub mod icon;
pub mod qr;
pub mod switch_intent;

#[cfg(target_os = "linux")]
pub mod linux_tray;
#[cfg(windows)]
pub mod win_tray;

use std::net::UdpSocket;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use tokio::sync::watch;

/// One authenticated/authenticating remote session (ESP32-C3 controller or a
/// phone sender connecting to this PC target).
#[derive(Clone, Debug)]
pub struct SessionInfo {
    pub peer: String,
    pub encrypted: bool,
    pub kbd: bool,
    pub mouse: bool,
    pub kbd_reports: u64,
    pub mouse_reports: u64,
}

/// Everything the tray UI needs to display.
#[derive(Clone, Debug)]
pub struct TargetStatus {
    pub name: String,
    pub port: u16,
    pub ip: Option<String>,
    /// Full `wifihid://IP:PORT/?psk=<64 hex>&bus=virtual&enc=1` pairing URI.
    pub uri: String,
    /// Raw PSK, kept so the URI can be rebuilt if the LAN address is refined
    /// from an accepted connection's local address.
    psk: [u8; 32],
    /// Masked PSK fingerprint, e.g. `00010203…1e1f`.
    pub psk_fingerprint: String,
    /// Log file the tray menu can open (`None` when the target logs to stdout).
    pub log_file: Option<PathBuf>,
    /// A controller has authenticated (this run) or the PSK was reused from a
    /// previous run: the target is paired and only waiting for a connection.
    pub paired: bool,
    pub listening: bool,
    pub discovery_ok: bool,
    #[allow(dead_code)]
    pub smoothing: bool,
    pub sessions: Vec<SessionInfo>,
    pub total_sessions: u64,
    pub last_event: String,
}

impl TargetStatus {
    pub fn connected(&self) -> bool {
        !self.sessions.is_empty()
    }

    #[allow(dead_code)]
    pub fn connected_encrypted(&self) -> bool {
        self.sessions.iter().any(|s| s.encrypted)
    }

    /// Short single-line tray tooltip (Windows szTip is limited to 127 chars).
    pub fn tooltip(&self) -> String {
        self.tooltip_text()
    }

    /// Linux tray tooltip (same wording as Windows now that both distinguish
    /// "paired / waiting for connection" from "never paired").
    #[cfg(target_os = "linux")]
    pub fn linux_tooltip(&self) -> String {
        self.tooltip_text()
    }

    fn tooltip_text(&self) -> String {
        let addr = match (&self.ip, self.listening) {
            (Some(ip), true) => format!("{ip}:{}", self.port),
            (Some(ip), false) => format!("{ip}:{} (启动中)", self.port),
            (None, true) => format!("0.0.0.0:{}", self.port),
            (None, false) => format!("端口 {}", self.port),
        };
        if let Some(s) = self.sessions.first() {
            let enc = if s.encrypted {
                "ChaCha20 加密"
            } else {
                "明文（未加密）"
            };
            let io = match (s.kbd, s.mouse) {
                (true, true) => "键盘+鼠标",
                (true, false) => "键盘",
                (false, true) => "鼠标",
                (false, false) => "待配置",
            };
            let more = if self.sessions.len() > 1 {
                format!(" 等{}个会话", self.sessions.len())
            } else {
                String::new()
            };
            truncate_chars(
                &format!(
                    "BreezeKeys {} · 已连接 {} · {enc} · {io}{more}",
                    self.name, s.peer
                ),
                126,
            )
        } else if self.listening {
            let state = if self.paired {
                "已配对 · 等待连接（右键显示二维码）"
            } else {
                "等待连接 · 右键显示配对二维码"
            };
            truncate_chars(
                &format!("BreezeKeys {} · 监听 {addr} · {state}", self.name),
                126,
            )
        } else {
            truncate_chars(&format!("BreezeKeys {} · 未监听 · 启动中…", self.name), 126)
        }
    }
}

fn truncate_chars(s: &str, max: usize) -> String {
    if s.chars().count() <= max {
        s.to_string()
    } else {
        let mut out: String = s.chars().take(max.saturating_sub(1)).collect();
        out.push('…');
        out
    }
}

/// Platform tray/menu bridge. `refresh` is called from any thread whenever the
/// status changes; implementations must be cheap and non-blocking.
pub trait TargetUi: Send + Sync {
    fn refresh(&self, status: &TargetStatus);
}

/// Spawns the platform tray UI and registers it on `shared` so status changes
/// are pushed to the icon/menu. Returns once the tray is ready.
pub fn start_platform_ui(shared: Arc<TargetShared>) -> anyhow::Result<()> {
    #[cfg(windows)]
    {
        let ui = win_tray::spawn(Arc::clone(&shared))?;
        shared.set_ui(ui);
        Ok(())
    }
    #[cfg(target_os = "linux")]
    {
        let ui = linux_tray::spawn(Arc::clone(&shared))?;
        shared.set_ui(ui);
        Ok(())
    }
    #[cfg(not(any(windows, target_os = "linux")))]
    {
        let _ = shared;
        anyhow::bail!("system tray UI is only implemented on Windows and Linux; pass --no-tray")
    }
}

/// Shared live status + shutdown signal handed to the receiver and the tray UI.
/// Minimum gap between two target->ESP switch intents. The ESP independently
/// rate-limits v1 intents at 300 ms, so anything above that only adds latency.
pub const SWITCH_COOLDOWN_MS: u64 = 250;

pub struct TargetShared {
    status: Mutex<TargetStatus>,
    ui: Mutex<Option<Arc<dyn TargetUi>>>,
    /// `false` -> running, `true` -> shutdown requested. A watch channel lets
    /// both the receiver loop and the tray loop observe the same request.
    shutdown: watch::Sender<bool>,
    /// Monotonic epoch and the last injected report time (edge-switch guard).
    switch_epoch: Instant,
    last_input_ms: AtomicU64,
    /// At most one target->ESP switch intent per [`SWITCH_COOLDOWN_MS`].
    switch_cooldown: Mutex<Option<Instant>>,
    /// Screen-edge switching is on by default; `--no-edge-switch` starts it
    /// off and the Windows tray menu toggles it at runtime.
    edge_switch: AtomicBool,
}

/// A cursor parked on a seam only counts while the target still receives ESP
/// input; a local mouse sitting idle must never switch hosts.
const INPUT_RECENT_MS: u64 = 1500;
/// Zone samples may start a little later than the edge latch (process start-up
/// plus the stationary window), so they get a longer recent-input window.
const ZONE_INPUT_RECENT_MS: u64 = 3000;

fn now_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

impl TargetShared {
    pub fn new(status: TargetStatus) -> Arc<Self> {
        Arc::new(Self {
            status: Mutex::new(status),
            ui: Mutex::new(None),
            shutdown: watch::channel(false).0,
            switch_epoch: Instant::now(),
            last_input_ms: AtomicU64::new(0),
            switch_cooldown: Mutex::new(None),
            edge_switch: AtomicBool::new(true),
        })
    }

    pub fn set_ui(&self, ui: Arc<dyn TargetUi>) {
        if let Ok(mut g) = self.ui.lock() {
            *g = Some(ui);
        }
        self.refresh();
    }

    pub fn snapshot(&self) -> TargetStatus {
        self.status
            .lock()
            .map(|g| g.clone())
            .unwrap_or_else(|e| e.into_inner().clone())
    }

    /// Mutates the status under the lock and then notifies the UI.
    pub fn mutate(&self, f: impl FnOnce(&mut TargetStatus)) {
        {
            let mut guard = match self.status.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            f(&mut guard);
        }
        self.refresh();
    }

    pub fn refresh(&self) {
        let ui = self.ui.lock().ok().and_then(|g| g.clone());
        if let Some(ui) = ui {
            ui.refresh(&self.snapshot());
        }
    }

    /// Whether the cursor watcher may send switch intents. Defaults to true.
    pub fn edge_switch_enabled(&self) -> bool {
        self.edge_switch.load(Ordering::Relaxed)
    }

    pub fn set_edge_switch(&self, enabled: bool) {
        self.edge_switch.store(enabled, Ordering::Relaxed);
    }

    /// Marks that the ESP's input just reached this target. Edge switching only
    /// fires for a cursor moved through the bridge (a local mouse sitting idle
    /// must not switch hosts).
    pub fn note_input(&self) {
        let ms = self.switch_epoch.elapsed().as_millis() as u64;
        self.last_input_ms.store(ms.max(1), Ordering::Relaxed);
    }

    /// True when an ESP HID report reached this target recently.
    pub fn input_recent(&self) -> bool {
        self.input_age_ms()
            .is_some_and(|age| age <= INPUT_RECENT_MS)
    }

    /// Longer window used by parked-cursor zone samples.
    pub fn zone_input_recent(&self) -> bool {
        self.input_age_ms()
            .is_some_and(|age| age <= ZONE_INPUT_RECENT_MS)
    }

    fn input_age_ms(&self) -> Option<u64> {
        let last = self.last_input_ms.load(Ordering::Relaxed);
        if last == 0 {
            return None;
        }
        let elapsed = self.switch_epoch.elapsed().as_millis() as u64;
        Some(elapsed.saturating_sub(last))
    }

    /// The PSK and the deduplicated peer IPs that may receive UDP intents.
    fn intent_targets(&self) -> ([u8; 32], Vec<String>) {
        let st = match self.status.lock() {
            Ok(g) => g,
            Err(e) => e.into_inner(),
        };
        let mut peers: Vec<String> = Vec::new();
        for s in &st.sessions {
            if let Some(ip) = switch_intent::peer_ip(&s.peer) {
                if !peers.iter().any(|p| p == ip) {
                    peers.push(ip.to_string());
                }
            }
        }
        (st.psk, peers)
    }

    /// Sends one v2 cursor-position sample (normalized X, 0..255). The ESP uses
    /// it only while the cursor parks on a host seam; samples elsewhere are
    /// dropped there. Silent when no ESP session is connected (this runs at
    /// ~10 Hz while the bridge is active).
    pub fn report_cursor_position(&self, pos: u8) -> bool {
        let (psk, peers) = self.intent_targets();
        let dgram = switch_intent::build_pos(&psk, now_ms(), pos);
        if peers.is_empty() {
            return false;
        }
        let socket = match UdpSocket::bind("0.0.0.0:0") {
            Ok(s) => s,
            Err(_) => return false,
        };
        let mut sent = false;
        for ip in peers {
            let target = format!("{ip}:{}", switch_intent::PORT);
            if socket.send_to(&dgram, &target).is_ok() {
                sent = true;
            }
        }
        sent
    }

    /// Sends a signed "switch to the left/right neighbour" intent to every
    /// connected client peer (the ESP controller listens on UDP 37653; other
    /// clients ignore the datagram). `manual` is true for tray menu actions and
    /// skips the recent-input guard. Returns true when at least one datagram
    /// was sent.
    pub fn request_host_switch(&self, delta: i8, manual: bool) -> bool {
        if delta != 1 && delta != -1 {
            return false;
        }
        let now = Instant::now();
        {
            let mut guard = match self.switch_cooldown.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            if let Some(last) = *guard {
                if now.duration_since(last) < Duration::from_millis(SWITCH_COOLDOWN_MS) {
                    println!("[pc] host-switch ignored (cooldown)");
                    return false;
                }
            }
            *guard = Some(now);
        }
        if !manual {
            if !self.input_recent() {
                println!("[pc] host-switch ignored (no recent ESP input)");
                return false;
            }
        }
        let (psk, peers) = self.intent_targets();
        if peers.is_empty() {
            println!("[pc] host-switch ignored (no connected client); pair the ESP first");
            return false;
        }
        let ts_ms = now_ms();
        let dgram = match switch_intent::build(&psk, ts_ms, delta) {
            Some(d) => d,
            None => return false,
        };
        let socket = match UdpSocket::bind("0.0.0.0:0") {
            Ok(s) => s,
            Err(e) => {
                println!("[pc] host-switch socket failed: {e}");
                return false;
            }
        };
        let mut sent = false;
        for ip in peers {
            let target = format!("{ip}:{}", switch_intent::PORT);
            match socket.send_to(&dgram, &target) {
                Ok(_) => {
                    sent = true;
                    println!(
                        "[pc] host-switch {} -> {target} ({})",
                        if delta > 0 { "next" } else { "previous" },
                        if manual { "tray" } else { "edge" }
                    );
                }
                Err(e) => println!("[pc] host-switch to {target} failed: {e}"),
            }
        }
        if sent {
            self.mutate(|st| {
                st.last_event = format!(
                    "已请求切换到{}（{}）",
                    if delta > 0 { "下一台" } else { "上一台" },
                    if manual { "托盘" } else { "贴边" }
                );
            });
        }
        sent
    }

    pub fn request_shutdown(&self) {
        // `send_replace` also works when no receiver currently exists.
        self.shutdown.send_replace(true);
    }

    /// Resolves once shutdown has been requested (immediately if it already was).
    pub fn shutdown_requested(&self) -> impl std::future::Future<Output = ()> + Send + 'static {
        let mut rx = self.shutdown.subscribe();
        async move {
            while !*rx.borrow_and_update() {
                if rx.changed().await.is_err() {
                    break;
                }
            }
        }
    }

    // ---- session helpers used by receiver.rs ----

    /// Refines the advertised LAN address once a client reaches us: the
    /// accepted socket's local address is by definition reachable from the
    /// LAN, unlike a heuristic adapter pick (VPN/TUN adapters may win the
    /// default route). Rebuilds the pairing URI; the QR window refreshes too.
    pub fn update_lan_ip(&self, ip: std::net::Ipv4Addr) {
        if ip.is_loopback() || ip.is_unspecified() {
            return;
        }
        let ip_text = ip.to_string();
        if self.snapshot().ip.as_deref() == Some(ip_text.as_str()) {
            return;
        }
        self.mutate(|st| {
            st.ip = Some(ip_text.clone());
            st.uri = qr::pairing_uri(&ip_text, st.port, &st.psk, "virtual", true);
            st.last_event = format!("LAN 地址 {ip_text}");
        });
    }

    /// Records the log file so the Linux tray menu's「打开状态/日志」can open it.
    pub fn set_log_file(&self, path: PathBuf) {
        self.mutate(|st| st.log_file = Some(path));
    }

    /// Marks the target as paired (PSK reused from a previous run, a
    /// controller authenticated, or a PSK was supplied on the command line).
    /// Drives the tray status row: 「已配对 · 等待连接」 instead of
    /// 「等待配对」, which read as "pairing was lost" after the device idled.
    pub fn set_paired(&self, paired: bool) {
        if self.snapshot().paired == paired {
            return;
        }
        self.mutate(|st| st.paired = paired);
    }

    pub fn session_begin(&self, peer: &str) {
        self.mutate(|st| {
            st.total_sessions += 1;
            st.last_event = format!("{peer} 已连接");
            if let Some(s) = st.sessions.iter_mut().find(|s| s.peer == peer) {
                *s = SessionInfo {
                    peer: peer.to_string(),
                    encrypted: false,
                    kbd: false,
                    mouse: false,
                    kbd_reports: 0,
                    mouse_reports: 0,
                };
            } else {
                st.sessions.push(SessionInfo {
                    peer: peer.to_string(),
                    encrypted: false,
                    kbd: false,
                    mouse: false,
                    kbd_reports: 0,
                    mouse_reports: 0,
                });
            }
        });
    }

    pub fn session_update(&self, peer: &str, f: impl FnOnce(&mut SessionInfo)) {
        self.mutate(|st| {
            if let Some(s) = st.sessions.iter_mut().find(|s| s.peer == peer) {
                f(s);
            }
        });
    }

    /// Updates counters without changing the last-event text.
    pub fn session_counters(&self, peer: &str, kbd: u64, mouse: u64) {
        self.mutate(|st| {
            if let Some(s) = st.sessions.iter_mut().find(|s| s.peer == peer) {
                s.kbd_reports = kbd;
                s.mouse_reports = mouse;
            }
        });
    }

    pub fn session_end(&self, peer: &str, reason: &str) {
        self.mutate(|st| {
            st.sessions.retain(|s| s.peer != peer);
            // A superseded or failed-auth session must not overwrite the
            // status of the session that is still active.
            if st.sessions.is_empty() {
                st.last_event = format!("{peer} 已断开：{reason}");
            }
        });
    }
}

/// `00010203…1e1f` style masked PSK fingerprint (never exposes the full key).
pub fn psk_fingerprint(psk: &[u8; 32]) -> String {
    let mut hex = String::with_capacity(64);
    for b in psk {
        hex.push_str(&format!("{b:02x}"));
    }
    format!("{}…{}", &hex[..8], &hex[hex.len() - 4..])
}

/// Builds the initial status before the receiver starts listening.
pub fn initial_status(
    name: &str,
    port: u16,
    psk: &[u8; 32],
    ip: Option<String>,
    smoothing: bool,
) -> TargetStatus {
    let ip_text = ip.clone().unwrap_or_else(|| "127.0.0.1".to_string());
    TargetStatus {
        name: name.to_string(),
        port,
        ip,
        uri: qr::pairing_uri(&ip_text, port, psk, "virtual", true),
        psk: *psk,
        psk_fingerprint: psk_fingerprint(psk),
        log_file: None,
        paired: false,
        listening: false,
        discovery_ok: false,
        smoothing,
        sessions: Vec::new(),
        total_sessions: 0,
        last_event: "启动中".to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn status(encrypted: bool) -> TargetStatus {
        TargetStatus {
            name: "PC-Target".into(),
            port: 37650,
            ip: Some("192.168.2.204".into()),
            uri: "wifihid://192.168.2.204:37650/?psk=x&bus=virtual&enc=1".into(),
            psk: [0u8; 32],
            psk_fingerprint: "00010203…1e1f".into(),
            log_file: None,
            paired: true,
            listening: true,
            discovery_ok: true,
            smoothing: true,
            sessions: vec![SessionInfo {
                peer: "192.168.2.244:50000".into(),
                encrypted,
                kbd: true,
                mouse: false,
                kbd_reports: 3,
                mouse_reports: 0,
            }],
            total_sessions: 1,
            last_event: "connected".into(),
        }
    }

    #[test]
    fn tooltip_reflects_listening_and_connected_states() {
        let mut st = status(false);
        st.sessions.clear();
        assert!(st.tooltip().contains("已配对 · 等待连接"));
        assert!(st.tooltip().contains("192.168.2.204:37650"));
        st.paired = false;
        assert!(st.tooltip().contains("等待连接 · 右键显示配对二维码"));

        let st = status(false);
        assert!(st.tooltip().contains("已连接 192.168.2.244:50000"));
        assert!(st.tooltip().contains("明文"));
        assert!(st.tooltip().contains("键盘"));

        let st = status(true);
        assert!(st.tooltip().contains("ChaCha20 加密"));
        assert!(st.connected_encrypted());
        assert!(st.tooltip().chars().count() <= 126);
    }

    #[test]
    fn psk_fingerprint_masks_the_key() {
        let psk = [0xABu8; 32];
        assert_eq!(psk_fingerprint(&psk), "abababab…abab");
        let mut psk2 = [0u8; 32];
        psk2[0] = 0xfa;
        psk2[31] = 0x0e;
        let fp = psk_fingerprint(&psk2);
        assert!(fp.starts_with("fa000000"));
        assert!(fp.ends_with("000e"));
        assert_eq!(fp.chars().count(), 13);
    }

    #[test]
    fn shared_status_tracks_sessions_and_shutdown() {
        let shared = TargetShared::new(initial_status(
            "PC",
            37650,
            &[0u8; 32],
            Some("10.0.0.2".into()),
            true,
        ));
        assert!(shared
            .snapshot()
            .uri
            .starts_with("wifihid://10.0.0.2:37650/?psk=0000"));
        assert!(shared.snapshot().uri.ends_with("&bus=virtual&enc=1"));
        // A connection from the real LAN refines the URI (and psk is kept).
        shared.update_lan_ip("127.0.0.1".parse().unwrap());
        assert_eq!(shared.snapshot().ip.as_deref(), Some("10.0.0.2"));
        shared.update_lan_ip("192.168.2.204".parse().unwrap());
        assert!(shared
            .snapshot()
            .uri
            .starts_with("wifihid://192.168.2.204:37650/?psk=0000"));
        assert!(shared.snapshot().uri.ends_with("&bus=virtual&enc=1"));
        shared.update_lan_ip("192.168.2.204".parse().unwrap());
        assert_eq!(shared.snapshot().ip.as_deref(), Some("192.168.2.204"));
        shared.session_begin("1.2.3.4:9");
        shared.session_update("1.2.3.4:9", |s| {
            s.encrypted = true;
            s.kbd = true;
        });
        shared.session_counters("1.2.3.4:9", 7, 2);
        let s = shared.snapshot();
        assert_eq!(s.total_sessions, 1);
        assert!(s.connected());
        assert!(s.connected_encrypted());
        assert_eq!(s.sessions[0].kbd_reports, 7);
        assert_eq!(s.sessions[0].mouse_reports, 2);
        shared.session_end("1.2.3.4:9", "closed");
        assert!(!shared.snapshot().connected());
        assert!(shared.snapshot().last_event.contains("已断开"));
        shared.request_shutdown();
    }

    #[test]
    fn stale_session_end_does_not_clobber_the_active_session() {
        let shared = TargetShared::new(initial_status(
            "PC",
            37650,
            &[0u8; 32],
            Some("10.0.0.2".into()),
            true,
        ));
        shared.session_begin("old:1");
        shared.session_begin("new:2");
        shared.session_end("old:1", "superseded");
        let st = shared.snapshot();
        assert_eq!(st.sessions.len(), 1);
        assert_eq!(st.sessions[0].peer, "new:2");
        assert_eq!(st.last_event, "new:2 已连接");
        shared.session_end("new:2", "closed");
        assert!(shared.snapshot().last_event.contains("已断开"));
    }
}
