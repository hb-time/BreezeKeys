//! PC target receiver: lets the ESP32-C3 controller (or a phone sender) treat
//! this computer as another input host, next to the Android phone.
//!
//! Implements the server side of Wire Protocol v1:
//!   - UDP 37652 discovery responder: "WHID-DISC/1" -> "WHID-DISC/1 name=... port=... bus=virtual proto=1 enc=1"
//!   - TCP server: HMAC-SHA256 challenge-response, optional ChaCha20-Poly1305
//!     encrypted record layer, DEV_CONFIG / KBD_REPORT / MOUSE_REPORT / PING
//!   - Windows: injects keys/mouse with SendInput (user-mode, no kernel driver)
//!   - Linux: injects keys/mouse through a `/dev/uinput` virtual device (`uinput.rs`)
//!   - Other platforms: log-only stub (for cargo check/tests)
//!   - Live status is published through [`TargetShared`] for the tray UI.

use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::{anyhow, bail, Context, Result};
use hmac::{Hmac, Mac};
use sha2::Sha256;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{watch, OwnedSemaphorePermit, Semaphore};

use crate::crypto::{derive_session_keys, open_record, record_total_len, seal_record, SessionKeys};
use crate::protocol::{
    self, encode_frame, msg, FrameParser, CONFIG_KEYBOARD, CONFIG_MASK, CONFIG_MOUSE, PSK_LEN,
};
use crate::target::TargetShared;

const DISC_PORT: u16 = 37652;
const DISC_PROBE: &[u8] = b"WHID-DISC/1";
const AUTH_TIMEOUT: Duration = Duration::from_millis(3000);
const IO_TIMEOUT: Duration = Duration::from_millis(5000);
const MAX_CONCURRENT_CONNECTIONS: usize = 8;

/// Tracks the latest authenticated session so a new AUTH_OK controller
/// immediately supersedes any lingering previous session.
struct ActiveSession {
    next_id: AtomicU64,
    tx: watch::Sender<u64>,
}

impl ActiveSession {
    fn new() -> Self {
        let (tx, _rx) = watch::channel(0u64);
        Self {
            next_id: AtomicU64::new(1),
            tx,
        }
    }

    fn claim(&self) -> (u64, watch::Receiver<u64>) {
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let rx = self.tx.subscribe();
        // Keep the highest id: a lower claim that races with a newer one must
        // never lower the value (that would evict the newer connection). The
        // receiver created above observes the winning value and is superseded
        // instead of superseding it.
        self.tx.send_if_modified(|current| {
            if id > *current {
                *current = id;
                true
            } else {
                false
            }
        });
        (id, rx)
    }
}

async fn wait_superseded(rx: &mut watch::Receiver<u64>, my_id: u64) {
    while *rx.borrow_and_update() == my_id {
        if rx.changed().await.is_err() {
            std::future::pending::<()>().await;
        }
    }
}

type HmacSha256 = Hmac<Sha256>;

fn hmac_sha256(key: &[u8], data: &[u8]) -> [u8; 32] {
    let mut mac = <HmacSha256 as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    let out = mac.finalize().into_bytes();
    let mut result = [0u8; 32];
    result.copy_from_slice(&out);
    result
}

pub fn sanitize_name(input: &str) -> String {
    let mut out = String::new();
    for ch in input.chars() {
        if ch.is_ascii_alphanumeric() || ch == '-' || ch == '_' || ch == '.' {
            out.push(ch);
        } else if (ch == ' ' || ch == '\t') && !out.ends_with('-') {
            out.push('-');
        }
    }
    while out.ends_with('-') {
        out.pop();
    }
    if out.is_empty() {
        out.push_str("PC");
    }
    out
}

/// Scores a local IPv4 candidate for the pairing URI. Real Wi-Fi/Ethernet LAN
/// addresses should win over VPN/TUN links (which often own the default route,
/// e.g. 172.19.0.1/30) and hypervisor/WSL virtual switches.
fn ipv4_score(name: &str, ip: std::net::Ipv4Addr, prefix: u8) -> i32 {
    let lname = name.to_ascii_lowercase();
    let mut score = 0;
    for hint in [
        "vethernet",
        "hyper-v",
        "wsl",
        "vmware",
        "virtualbox",
        "vbox",
        "tun",
        "tap",
        "wireguard",
        "tailscale",
        "zerotier",
        "docker",
        "loopback",
        "bluetooth",
        "npcap",
    ] {
        if lname.contains(hint) {
            score -= 50;
            break;
        }
    }
    // /30, /31 and /32 point-to-point links are typical for VPN/TUN adapters.
    if prefix >= 30 || prefix == 0 {
        score -= 30;
    }
    if ip.is_link_local() {
        score -= 100;
    }
    if ip.is_private() {
        score += 20;
    }
    match ip.octets() {
        [192, 168, ..] => score += 10,
        [10, ..] => score += 5,
        _ => {}
    }
    score
}

/// Best LAN IPv4 for the pairing URI. Refined later from the accepted TCP
/// connection's local address (`TargetShared::update_lan_ip`).
pub fn local_ipv4() -> Option<std::net::Ipv4Addr> {
    let ifaces = if_addrs::get_if_addrs().ok()?;
    let mut best: Option<(i32, std::net::Ipv4Addr)> = None;
    for iface in &ifaces {
        let v4 = match &iface.addr {
            if_addrs::IfAddr::V4(v4) => v4,
            _ => continue,
        };
        if v4.ip.is_loopback()
            || v4.ip.is_link_local()
            || v4.ip.is_unspecified()
            || v4.ip.is_broadcast()
        {
            continue;
        }
        #[cfg(windows)]
        let label = format!("{} {}", iface.name, iface.adapter_name);
        #[cfg(not(windows))]
        let label = iface.name.clone();
        let score = ipv4_score(&label, v4.ip, v4.prefixlen);
        if best.map(|(s, _)| score > s).unwrap_or(true) {
            best = Some((score, v4.ip));
        }
    }
    best.map(|(_, ip)| ip)
}

/// HID usage -> Windows Set 1 scan code (+ extended flag).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn usage_to_scan(usage: u8) -> Option<(u8, bool)> {
    match usage {
        0xE0 => Some((0x1D, false)), // Left Ctrl
        0xE1 => Some((0x2A, false)), // Left Shift
        0xE2 => Some((0x38, false)), // Left Alt
        0xE3 => Some((0x5B, true)),  // Left GUI
        0xE4 => Some((0x1D, true)),  // Right Ctrl
        0xE5 => Some((0x36, false)), // Right Shift
        0xE6 => Some((0x38, true)),  // Right Alt
        0xE7 => Some((0x5C, true)),  // Right GUI
        _ => {
            for scan in 0u8..=0x58 {
                if crate::keymap::scan_to_usage(scan, false) == Some(usage) {
                    return Some((scan, false));
                }
            }
            for scan in 0u8..=0x5D {
                if crate::keymap::scan_to_usage(scan, true) == Some(usage) {
                    return Some((scan, true));
                }
            }
            None
        }
    }
}

#[cfg(windows)]
mod platform {
    use std::mem::{size_of, zeroed};
    use std::sync::{Arc, Condvar, Mutex};
    use std::thread::JoinHandle;
    use std::time::{Duration, Instant};

    use windows_sys::Win32::Foundation::POINT;
    use windows_sys::Win32::Media::{timeBeginPeriod, timeEndPeriod};
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
        SendInput, INPUT, INPUT_KEYBOARD, INPUT_MOUSE, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY,
        KEYEVENTF_KEYUP, KEYEVENTF_SCANCODE, KEYEVENTF_UNICODE, MOUSEEVENTF_HWHEEL,
        MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP,
        MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_WHEEL, MOUSEEVENTF_XDOWN,
        MOUSEEVENTF_XUP, MOUSEINPUT,
    };
    use windows_sys::Win32::UI::WindowsAndMessaging::{GetCursorPos, SetCursorPos};

    use super::usage_to_scan;

    fn is_modifier(usage: u8) -> bool {
        (0xE0..=0xE7).contains(&usage)
    }

    /// Raise the Windows system timer to 1 ms while this session lives so the
    /// 8 ms motion/repeat pumps are not rounded up to the default 15.6 ms tick.
    struct TimerResolution;

    impl TimerResolution {
        fn new() -> Self {
            unsafe {
                timeBeginPeriod(1);
            }
            Self
        }
    }

    impl Drop for TimerResolution {
        fn drop(&mut self) {
            unsafe {
                timeEndPeriod(1);
            }
        }
    }

    struct RepeatKey {
        usage: u8,
        next_at: Instant,
    }

    struct RepeatState {
        key: Option<RepeatKey>,
        stop: bool,
    }

    /// Typematic repeat pump for held non-modifier keys: 500 ms initial delay,
    /// then a keydown every 33 ms (~30/s). Sleeps on a Condvar with zero
    /// wakeups while no key is held, and exits cleanly when `stop` is set.
    fn spawn_repeat_pump() -> (Arc<(Mutex<RepeatState>, Condvar)>, JoinHandle<()>) {
        let pair = Arc::new((
            Mutex::new(RepeatState {
                key: None,
                stop: false,
            }),
            Condvar::new(),
        ));
        let pump = Arc::clone(&pair);
        let handle = std::thread::Builder::new()
            .name("wifihid-repeat".into())
            .spawn(move || {
                let (lock, cv) = &*pump;
                loop {
                    let fire = {
                        let mut st = lock.lock().unwrap_or_else(|e| e.into_inner());
                        loop {
                            if st.stop {
                                return;
                            }
                            match &mut st.key {
                                None => {
                                    st = cv.wait(st).unwrap_or_else(|e| e.into_inner());
                                }
                                Some(k) => {
                                    let now = Instant::now();
                                    if now >= k.next_at {
                                        let usage = k.usage;
                                        k.next_at = now + Duration::from_millis(33);
                                        break usage;
                                    }
                                    let wait = k.next_at.saturating_duration_since(now);
                                    let (guard, _) = cv
                                        .wait_timeout(st, wait)
                                        .unwrap_or_else(|e| e.into_inner());
                                    st = guard;
                                }
                            }
                        }
                    };
                    if let Some(i) = Injector::key_input(fire, true) {
                        Injector::send(&[i]);
                    }
                }
            })
            .expect("spawn repeat pump");
        (pair, handle)
    }

    struct MotionState {
        pending_x: f32,
        pending_y: f32,
        stop: bool,
    }

    /// Fraction of the remaining delta applied per 8 ms tick (light smoothing:
    /// keeps the 125 Hz pump while roughly halving the follow-up latency of the
    /// old 0.55 step).
    const SMOOTH_FRACTION: f32 = 0.80;

    impl MotionState {
        fn has_step(&self) -> bool {
            (self.pending_x * SMOOTH_FRACTION).round() as i32 != 0
                || (self.pending_y * SMOOTH_FRACTION).round() as i32 != 0
        }

        fn take_step(&mut self) -> (i32, i32) {
            let ix = (self.pending_x * SMOOTH_FRACTION).round() as i32;
            let iy = (self.pending_y * SMOOTH_FRACTION).round() as i32;
            self.pending_x -= ix as f32;
            self.pending_y -= iy as f32;
            (ix, iy)
        }
    }

    /// 125 Hz motion pump: turns jittery/sparse pointer deltas from the BLE
    /// touchpad into smooth sub-steps (~0.80 of the remaining delta every
    /// 8 ms). Sleeps on a Condvar with zero idle wakeups and wakes immediately
    /// on the first displacement packet.
    fn spawn_motion_pump() -> (Arc<(Mutex<MotionState>, Condvar)>, JoinHandle<()>) {
        let pair = Arc::new((
            Mutex::new(MotionState {
                pending_x: 0.0,
                pending_y: 0.0,
                stop: false,
            }),
            Condvar::new(),
        ));
        let pump = Arc::clone(&pair);
        let handle = std::thread::Builder::new()
            .name("wifihid-motion".into())
            .spawn(move || {
                let (lock, cv) = &*pump;
                let mut next_tick: Option<Instant> = None;
                loop {
                    let (ix, iy) = {
                        let mut m = lock.lock().unwrap_or_else(|e| e.into_inner());
                        loop {
                            if m.stop {
                                return;
                            }
                            if !m.has_step() {
                                next_tick = None;
                                m = cv.wait(m).unwrap_or_else(|e| e.into_inner());
                                continue;
                            }
                            if let Some(deadline) = next_tick {
                                let now = Instant::now();
                                if now < deadline {
                                    let wait = deadline.saturating_duration_since(now);
                                    let (guard, _) =
                                        cv.wait_timeout(m, wait).unwrap_or_else(|e| e.into_inner());
                                    m = guard;
                                    continue;
                                }
                            }
                            let step = m.take_step();
                            next_tick = if m.has_step() {
                                Some(Instant::now() + Duration::from_millis(8))
                            } else {
                                None
                            };
                            break step;
                        }
                    };
                    if ix != 0 || iy != 0 {
                        move_cursor(ix, iy);
                    }
                }
            })
            .expect("spawn motion pump");
        (pair, handle)
    }

    fn move_cursor(dx: i32, dy: i32) {
        /* Exact 1:1 pixel deltas regardless of Windows pointer-speed /
         * acceleration ("Enhance pointer precision"). */
        let mut pt = POINT { x: 0, y: 0 };
        let ok = unsafe { GetCursorPos(&mut pt) };
        if ok != 0 {
            unsafe {
                SetCursorPos(pt.x + dx, pt.y + dy);
            }
        }
    }

    pub struct Injector {
        active_keys: Vec<u8>,
        text_chars: Vec<u16>,
        buttons: u8,
        motion: Option<Arc<(Mutex<MotionState>, Condvar)>>,
        repeat: Arc<(Mutex<RepeatState>, Condvar)>,
        repeat_thread: Option<JoinHandle<()>>,
        motion_thread: Option<JoinHandle<()>>,
        _timer: TimerResolution,
        pub kbd_reports: u64,
        pub mouse_reports: u64,
    }

    impl Injector {
        pub fn new(smooth: bool) -> anyhow::Result<Self> {
            // Keep the 1 ms timer active before starting the pumps so their
            // Condvar timeouts are not rounded to the 15.6 ms default tick.
            let timer = TimerResolution::new();
            let (repeat, repeat_thread) = spawn_repeat_pump();
            let (motion, motion_thread) = if smooth {
                let (m, h) = spawn_motion_pump();
                (Some(m), Some(h))
            } else {
                (None, None)
            };
            Ok(Self {
                active_keys: Vec::new(),
                text_chars: Vec::new(),
                buttons: 0,
                motion,
                repeat,
                repeat_thread: Some(repeat_thread),
                motion_thread,
                _timer: timer,
                kbd_reports: 0,
                mouse_reports: 0,
            })
        }

        fn send(inputs: &[INPUT]) {
            if inputs.is_empty() {
                return;
            }
            let sent = unsafe {
                SendInput(
                    inputs.len() as u32,
                    inputs.as_ptr(),
                    size_of::<INPUT>() as i32,
                )
            };
            if sent as usize != inputs.len() {
                eprintln!("[pc] SendInput injected {sent}/{} inputs", inputs.len());
            }
        }

        fn key_input(usage: u8, down: bool) -> Option<INPUT> {
            let (scan, extended) = usage_to_scan(usage)?;
            let mut flags = KEYEVENTF_SCANCODE;
            if extended {
                flags |= KEYEVENTF_EXTENDEDKEY;
            }
            if !down {
                flags |= KEYEVENTF_KEYUP;
            }
            let mut input: INPUT = unsafe { zeroed() };
            input.r#type = INPUT_KEYBOARD;
            input.Anonymous.ki = KEYBDINPUT {
                wVk: 0,
                wScan: scan as u16,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: 0,
            };
            Some(input)
        }

        fn unicode_input(ch: u16, down: bool) -> INPUT {
            let mut flags = KEYEVENTF_UNICODE;
            if !down {
                flags |= KEYEVENTF_KEYUP;
            }
            let mut input: INPUT = unsafe { zeroed() };
            input.r#type = INPUT_KEYBOARD;
            input.Anonymous.ki = KEYBDINPUT {
                wVk: 0,
                wScan: ch,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: 0,
            };
            input
        }

        fn mouse_input(flags: u32, dx: i32, dy: i32, data: u32) -> INPUT {
            let mut input: INPUT = unsafe { zeroed() };
            input.r#type = INPUT_MOUSE;
            input.Anonymous.mi = MOUSEINPUT {
                dx,
                dy,
                mouseData: data,
                dwFlags: flags,
                time: 0,
                dwExtraInfo: 0,
            };
            input
        }

        /// Splits the full-state diff into release/press groups so modifiers can
        /// be applied before the letter: Windows occasionally evaluated a
        /// synthetic Shift+letter batch without the Shift and produced a
        /// lowercase letter right after Enter. Modifier key-down now goes out
        /// in its own SendInput call before the non-modifier key.
        fn split_key_changes(
            active: &[u8],
            new_keys: &[u8],
        ) -> (Vec<u8>, Vec<u8>, Vec<u8>, Vec<u8>) {
            let mut released_keys = Vec::new();
            let mut released_mods = Vec::new();
            for &u in active {
                if !new_keys.contains(&u) {
                    if is_modifier(u) {
                        released_mods.push(u);
                    } else {
                        released_keys.push(u);
                    }
                }
            }
            let mut pressed_mods = Vec::new();
            let mut pressed_keys = Vec::new();
            for &u in new_keys {
                if !active.contains(&u) {
                    if is_modifier(u) {
                        pressed_mods.push(u);
                    } else {
                        pressed_keys.push(u);
                    }
                }
            }
            (released_keys, released_mods, pressed_mods, pressed_keys)
        }

        fn send_key_group(usages: &[u8], down: bool) {
            let mut inputs = Vec::new();
            for &u in usages {
                if let Some(i) = Self::key_input(u, down) {
                    inputs.push(i);
                } else {
                    eprintln!("[pc] no scan code for HID usage 0x{u:02x}");
                }
            }
            Self::send(&inputs);
        }

        /// Full-state 8-byte boot keyboard report: press/release diffs only.
        pub fn keyboard(&mut self, report: &[u8; 8]) {
            let mut new_keys: Vec<u8> = Vec::new();
            for bit in 0..8 {
                if report[0] & (1 << bit) != 0 {
                    let usage = 0xE0u8 + bit;
                    if !new_keys.contains(&usage) {
                        new_keys.push(usage);
                    }
                }
            }
            for &k in &report[2..8] {
                if k != 0 && !new_keys.contains(&k) {
                    new_keys.push(k);
                }
            }
            let (released_keys, released_mods, pressed_mods, pressed_keys) =
                Self::split_key_changes(&self.active_keys, &new_keys);
            Self::send_key_group(&released_keys, false);
            Self::send_key_group(&released_mods, false);
            Self::send_key_group(&pressed_mods, true);
            if !pressed_mods.is_empty() && !pressed_keys.is_empty() {
                std::thread::sleep(Duration::from_millis(2));
            }
            Self::send_key_group(&pressed_keys, true);
            // Track the newest held non-modifier key for typematic repeat.
            let now = Instant::now();
            {
                let mut st = self.repeat.0.lock().unwrap_or_else(|e| e.into_inner());
                let newly = new_keys
                    .iter()
                    .rev()
                    .find(|u| !self.active_keys.contains(u) && !is_modifier(**u))
                    .copied();
                let mut changed = false;
                if let Some(u) = newly {
                    st.key = Some(RepeatKey {
                        usage: u,
                        next_at: now + Duration::from_millis(500),
                    });
                    changed = true;
                } else if let Some(k) = &st.key {
                    if !new_keys.contains(&k.usage) {
                        st.key =
                            new_keys
                                .iter()
                                .rev()
                                .find(|u| !is_modifier(**u))
                                .map(|&u| RepeatKey {
                                    usage: u,
                                    next_at: now + Duration::from_millis(500),
                                });
                        changed = true;
                    }
                }
                if changed {
                    self.repeat.1.notify_one();
                }
            }
            self.active_keys = new_keys;
            self.kbd_reports += 1;
        }

        /// Unicode text report: one BMP UTF-16 code unit at bytes 2..3. A zero
        /// unit releases the previous character.
        fn text_unit(report: &[u8; 8]) -> u16 {
            u16::from_le_bytes([report[2], report[3]])
        }

        pub fn keyboard_text(&mut self, report: &[u8; 8]) {
            {
                let mut st = self.repeat.0.lock().unwrap_or_else(|e| e.into_inner());
                if st.key.take().is_some() {
                    self.repeat.1.notify_one();
                }
            }
            let mut inputs = Vec::new();
            for ch in self.text_chars.drain(..) {
                inputs.push(Self::unicode_input(ch, false));
            }
            for &u in &self.active_keys {
                if let Some(i) = Self::key_input(u, false) {
                    inputs.push(i);
                }
            }
            self.active_keys.clear();
            let unit = Self::text_unit(report);
            if !inputs.is_empty() {
                Self::send(&inputs);
                inputs.clear();
                // Let Windows commit the release/ASCII state before Unicode.
                std::thread::sleep(Duration::from_millis(2));
            }
            if unit != 0 {
                inputs.push(Self::unicode_input(unit, true));
                self.text_chars.push(unit);
            }
            Self::send(&inputs);
            self.kbd_reports += 1;
        }

        /// 7-byte protocol MOUSE_REPORT: buttons, dx i16, dy i16, wheel i8, hwheel i8.
        pub fn mouse(&mut self, report: &[u8; 7]) {
            let new_buttons = report[0] & 0x1F;
            let dx = i16::from_le_bytes([report[1], report[2]]);
            let dy = i16::from_le_bytes([report[3], report[4]]);
            let wheel = report[5] as i8;
            let hwheel = report[6] as i8;

            let map: [(u8, u32, u32, u32); 5] = [
                (1 << 0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0),
                (1 << 1, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0),
                (1 << 2, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0),
                (1 << 3, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, 1), // XBUTTON1
                (1 << 4, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, 2), // XBUTTON2
            ];
            let mut inputs = Vec::new();
            for (bit, down_flag, up_flag, xdata) in map {
                let was = (self.buttons & bit) != 0;
                let now = (new_buttons & bit) != 0;
                if !was && now {
                    inputs.push(Self::mouse_input(down_flag, 0, 0, xdata));
                } else if was && !now {
                    inputs.push(Self::mouse_input(up_flag, 0, 0, xdata));
                }
            }
            if dx != 0 || dy != 0 {
                if let Some(motion) = &self.motion {
                    let mut m = motion.0.lock().unwrap_or_else(|e| e.into_inner());
                    let was_active = m.has_step();
                    m.pending_x += dx as f32;
                    m.pending_y += dy as f32;
                    if !was_active && m.has_step() {
                        motion.1.notify_one();
                    }
                } else {
                    move_cursor(dx as i32, dy as i32);
                }
            }
            if wheel != 0 {
                inputs.push(Self::mouse_input(
                    MOUSEEVENTF_WHEEL,
                    0,
                    0,
                    (wheel as i32 * 120) as u32,
                ));
            }
            if hwheel != 0 {
                inputs.push(Self::mouse_input(
                    MOUSEEVENTF_HWHEEL,
                    0,
                    0,
                    (hwheel as i32 * 120) as u32,
                ));
            }
            Self::send(&inputs);
            self.buttons = new_buttons;
            self.mouse_reports += 1;
        }

        pub fn release_keyboard(&mut self) {
            {
                let mut st = self.repeat.0.lock().unwrap_or_else(|e| e.into_inner());
                if st.key.take().is_some() {
                    self.repeat.1.notify_one();
                }
            }
            let mut inputs = Vec::new();
            for ch in self.text_chars.drain(..) {
                inputs.push(Self::unicode_input(ch, false));
            }
            for &u in &self.active_keys {
                if let Some(i) = Self::key_input(u, false) {
                    inputs.push(i);
                }
            }
            Self::send(&inputs);
            self.active_keys.clear();
        }

        pub fn release_mouse(&mut self) {
            if let Some(motion) = &self.motion {
                let mut m = motion.0.lock().unwrap_or_else(|e| e.into_inner());
                m.pending_x = 0.0;
                m.pending_y = 0.0;
            }
            if self.buttons != 0 {
                let zero = [0u8; 7];
                self.mouse(&zero);
            }
        }

        pub fn release_all(&mut self) {
            self.release_keyboard();
            self.release_mouse();
        }
    }

    impl Drop for Injector {
        fn drop(&mut self) {
            // Stop background pumps before releasing inputs so no late repeat
            // or smoothed delta fires after the session ends.
            {
                let mut st = self.repeat.0.lock().unwrap_or_else(|e| e.into_inner());
                st.stop = true;
                st.key = None;
                self.repeat.1.notify_all();
            }
            if let Some(motion) = &self.motion {
                let mut m = motion.0.lock().unwrap_or_else(|e| e.into_inner());
                m.stop = true;
                m.pending_x = 0.0;
                m.pending_y = 0.0;
                motion.1.notify_all();
            }
            if let Some(h) = self.repeat_thread.take() {
                let _ = h.join();
            }
            if let Some(h) = self.motion_thread.take() {
                let _ = h.join();
            }
            self.release_all();
        }
    }

    #[cfg(test)]
    mod tests {
        use super::Injector;

        #[test]
        fn split_key_changes_applies_modifiers_before_letters() {
            let (rk, rm, pm, pk) = Injector::split_key_changes(&[], &[0xE1, 0x07]);
            assert!(rk.is_empty() && rm.is_empty());
            assert_eq!(pm, vec![0xE1], "Shift is pressed first");
            assert_eq!(pk, vec![0x07], "letter is pressed after the modifier");

            let (rk, rm, pm, pk) = Injector::split_key_changes(&[0xE1, 0x07], &[]);
            assert_eq!(rk, vec![0x07], "letter is released first");
            assert_eq!(rm, vec![0xE1], "modifier is released last");
            assert!(pm.is_empty() && pk.is_empty());
        }

        #[test]
        fn split_key_changes_preserves_held_modifiers() {
            let (rk, rm, pm, pk) = Injector::split_key_changes(&[0xE1, 0x04], &[0xE1, 0x05]);
            assert_eq!(rk, vec![0x04]);
            assert!(rm.is_empty(), "Shift stays held");
            assert!(pm.is_empty());
            assert_eq!(pk, vec![0x05]);
        }

        #[test]
        fn unicode_text_report_carries_bmp_code_units() {
            let mut report = [0u8; 8];
            report[1] = 0x02;
            report[2] = 0x2D; // U+4E2D "中"
            report[3] = 0x4E;
            assert_eq!(Injector::text_unit(&report), 0x4E2D);
            report[2] = 0;
            report[3] = 0;
            assert_eq!(Injector::text_unit(&report), 0, "release has no unit");
        }
    }
}

#[cfg(target_os = "linux")]
use crate::uinput as platform;

#[cfg(not(any(windows, target_os = "linux")))]
mod platform {
    pub struct Injector {
        active: Vec<u8>,
        buttons: u8,
        pub kbd_reports: u64,
        pub mouse_reports: u64,
    }

    impl Injector {
        pub fn new(_smooth: bool) -> anyhow::Result<Self> {
            Ok(Self {
                active: Vec::new(),
                buttons: 0,
                kbd_reports: 0,
                mouse_reports: 0,
            })
        }

        pub fn keyboard(&mut self, report: &[u8; 8]) {
            let mut keys = Vec::new();
            for bit in 0..8 {
                if report[0] & (1 << bit) != 0 {
                    keys.push(0xE0u8 + bit);
                }
            }
            for &k in &report[2..8] {
                if k != 0 {
                    keys.push(k);
                }
            }
            self.active = keys;
            self.kbd_reports += 1;
        }

        /// Marker 0x02 reports have no platform backend here; count them like a
        /// normal report so the session stays alive.
        pub fn keyboard_text(&mut self, report: &[u8; 8]) {
            self.keyboard(report);
        }

        pub fn mouse(&mut self, report: &[u8; 7]) {
            self.buttons = report[0] & 0x1F;
            self.mouse_reports += 1;
            let _ = report;
        }

        pub fn release_keyboard(&mut self) {
            self.active.clear();
        }

        pub fn release_mouse(&mut self) {
            self.buttons = 0;
        }

        pub fn release_all(&mut self) {
            self.release_keyboard();
            self.release_mouse();
        }
    }
}

struct Wire {
    stream: TcpStream,
    parser: FrameParser,
    pending: std::collections::VecDeque<(u8, Vec<u8>)>,
    encrypted: bool,
    keys: Option<SessionKeys>,
    tx_seq: u64,
    rx_seq: u64,
    raw: Vec<u8>,
    psk: [u8; PSK_LEN],
    nonce: [u8; 32],
    kbd_enabled: bool,
    mouse_enabled: bool,
}

impl Wire {
    async fn send_plain(&mut self, msg_type: u8, payload: &[u8]) -> Result<()> {
        let frame = encode_frame(msg_type, payload)?;
        self.stream
            .write_all(&frame)
            .await
            .context("write plaintext frame")?;
        Ok(())
    }

    async fn send_frame(&mut self, msg_type: u8, payload: &[u8]) -> Result<()> {
        let frame = encode_frame(msg_type, payload)?;
        if self.encrypted {
            let keys = self
                .keys
                .as_ref()
                .ok_or_else(|| anyhow!("missing session keys"))?;
            let record = seal_record(&keys.s2c, self.tx_seq, &frame)?;
            self.tx_seq = self.tx_seq.wrapping_add(1);
            self.stream
                .write_all(&record)
                .await
                .context("write encrypted record")?;
        } else {
            self.stream.write_all(&frame).await.context("write frame")?;
        }
        Ok(())
    }

    /// Reads bytes once and decodes as many complete frames as possible.
    async fn fill(&mut self) -> Result<()> {
        let mut buf = [0u8; 512];
        let n = tokio::time::timeout(IO_TIMEOUT, self.stream.read(&mut buf))
            .await
            .map_err(|_| anyhow!("heartbeat timeout (no data for 5 s)"))??;
        if n == 0 {
            bail!("connection closed by peer");
        }
        if self.encrypted {
            self.raw.extend_from_slice(&buf[..n]);
        } else {
            let frames = self
                .parser
                .feed(&buf[..n])
                .map_err(|e| anyhow!("framing violation: {e}"))?;
            self.pending.extend(frames);
        }
        Ok(())
    }

    async fn next_frame(&mut self) -> Result<(u8, Vec<u8>)> {
        loop {
            if self.encrypted {
                while let Some(total) = record_total_len(&self.raw)? {
                    if self.raw.len() < total {
                        break;
                    }
                    let record: Vec<u8> = self.raw.drain(..total).collect();
                    let keys = self
                        .keys
                        .as_ref()
                        .ok_or_else(|| anyhow!("missing session keys"))?;
                    let (seq, plain) = open_record(&keys.c2s, &record)?;
                    if seq != self.rx_seq {
                        bail!(
                            "protocol violation: encrypted record sequence mismatch (expected {}, got {})",
                            self.rx_seq,
                            seq
                        );
                    }
                    self.rx_seq = self.rx_seq.wrapping_add(1);
                    let mut parser = FrameParser::new();
                    let frames = parser
                        .feed(&plain)
                        .map_err(|e| anyhow!("invalid inner frame: {e}"))?;
                    if frames.len() != 1 || !parser.is_empty() {
                        bail!("protocol violation: record must contain exactly one v1 frame");
                    }
                    return Ok(frames.into_iter().next().expect("length checked"));
                }
            }
            if let Some(frame) = self.pending.pop_front() {
                return Ok(frame);
            }
            self.fill().await?;
        }
    }
}

async fn read_plain_frame(
    stream: &mut TcpStream,
    parser: &mut FrameParser,
    timeout: Duration,
) -> Result<(u8, Vec<u8>)> {
    let mut buf = [0u8; 256];
    let deadline = tokio::time::Instant::now() + timeout;
    loop {
        let n = tokio::time::timeout_at(deadline, stream.read(&mut buf))
            .await
            .map_err(|_| anyhow!("auth timeout"))??;
        if n == 0 {
            bail!("connection closed during authentication");
        }
        let frames = parser
            .feed(&buf[..n])
            .map_err(|e| anyhow!("framing violation: {e}"))?;
        if let Some(f) = frames.into_iter().next() {
            return Ok(f);
        }
    }
}

/// Turns protocol reports into local input.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InjectMode {
    /// Create a virtual keyboard/mouse per session (Linux: `/dev/uinput`,
    /// Windows: `SendInput`).
    Real,
    /// Validate and count reports only (`--no-inject`): used by packaging
    /// tests/CI and for diagnosing the protocol on machines where
    /// `/dev/uinput` is not available. Nothing is injected.
    CountOnly,
}

/// Report consumer behind an [`InjectMode`].
trait ReportSink: Send {
    fn keyboard(&mut self, report: &[u8; 8]);
    /// Unicode text report (KBD_REPORT marker 0x02): bytes 2..3 carry a
    /// UTF-16LE BMP code unit. The default sink treats it as a normal report.
    fn keyboard_text(&mut self, report: &[u8; 8]) {
        self.keyboard(report);
    }
    /// Drops queued non-ASCII text when the keyboard is disabled.
    fn cancel_text(&mut self) {}
    fn mouse(&mut self, report: &[u8; 7]);
    fn release_keyboard(&mut self);
    fn release_mouse(&mut self);
    fn release_all(&mut self);
    fn kbd_reports(&self) -> u64;
    fn mouse_reports(&self) -> u64;
}

impl ReportSink for platform::Injector {
    fn keyboard(&mut self, report: &[u8; 8]) {
        platform::Injector::keyboard(self, report)
    }
    fn keyboard_text(&mut self, report: &[u8; 8]) {
        platform::Injector::keyboard_text(self, report)
    }
    fn cancel_text(&mut self) {
        #[cfg(target_os = "linux")]
        platform::Injector::cancel_text(self);
    }
    fn mouse(&mut self, report: &[u8; 7]) {
        platform::Injector::mouse(self, report)
    }
    fn release_keyboard(&mut self) {
        platform::Injector::release_keyboard(self)
    }
    fn release_mouse(&mut self) {
        platform::Injector::release_mouse(self)
    }
    fn release_all(&mut self) {
        platform::Injector::release_all(self)
    }
    fn kbd_reports(&self) -> u64 {
        self.kbd_reports
    }
    fn mouse_reports(&self) -> u64 {
        self.mouse_reports
    }
}

/// `--no-inject` sink: keeps counters (so the tray/log stats stay meaningful)
/// and accepts every valid report without touching the input subsystem.
#[derive(Default)]
struct CountOnlyInjector {
    kbd_reports: u64,
    mouse_reports: u64,
}

impl ReportSink for CountOnlyInjector {
    fn keyboard(&mut self, _report: &[u8; 8]) {
        self.kbd_reports += 1;
    }
    fn mouse(&mut self, _report: &[u8; 7]) {
        self.mouse_reports += 1;
    }
    fn release_keyboard(&mut self) {}
    fn release_mouse(&mut self) {}
    fn release_all(&mut self) {}
    fn kbd_reports(&self) -> u64 {
        self.kbd_reports
    }
    fn mouse_reports(&self) -> u64 {
        self.mouse_reports
    }
}

async fn handle_connection(
    stream: TcpStream,
    psk: [u8; PSK_LEN],
    peer: std::net::SocketAddr,
    smooth: bool,
    mode: InjectMode,
    shared: Arc<TargetShared>,
    active_session: Arc<ActiveSession>,
    _permit: OwnedSemaphorePermit,
) -> Result<()> {
    let peer_str = peer.to_string();
    // The local address of an accepted connection is reachable from the LAN
    // by definition; use it to correct the advertised pairing URI if needed.
    if let Ok(std::net::SocketAddr::V4(local)) = stream.local_addr() {
        shared.update_lan_ip(*local.ip());
    }
    shared.session_begin(&peer_str);
    let result = handle_connection_inner(
        stream,
        psk,
        peer,
        smooth,
        mode,
        &shared,
        &peer_str,
        &active_session,
    )
    .await;
    let reason = match &result {
        Ok(()) => "closed cleanly".to_string(),
        Err(e) => e.to_string(),
    };
    shared.session_end(&peer_str, &reason);
    result
}

async fn handle_connection_inner(
    mut stream: TcpStream,
    psk: [u8; PSK_LEN],
    peer: std::net::SocketAddr,
    smooth: bool,
    mode: InjectMode,
    shared: &TargetShared,
    peer_str: &str,
    active_session: &ActiveSession,
) -> Result<()> {
    stream.set_nodelay(true).ok();
    let mut nonce = [0u8; 32];
    getrandom::getrandom(&mut nonce).map_err(|e| anyhow!("getrandom failed: {e}"))?;
    stream
        .write_all(&encode_frame(msg::AUTH_CHALLENGE, &nonce)?)
        .await
        .context("send AUTH_CHALLENGE")?;

    let mut parser = FrameParser::new();
    let (ftype, payload) = read_plain_frame(&mut stream, &mut parser, AUTH_TIMEOUT).await?;
    if ftype != msg::AUTH_RESPONSE || payload.len() != 32 {
        bail!(
            "protocol violation: expected AUTH_RESPONSE(32), got type 0x{ftype:02x} len {}",
            payload.len()
        );
    }
    let expected = hmac_sha256(&psk, &nonce);
    let mut mac = <HmacSha256 as Mac>::new_from_slice(&psk).expect("HMAC accepts any key");
    mac.update(&nonce);
    let auth_ok = mac.verify_slice(&payload).is_ok() && payload == expected;
    if !auth_ok {
        let _ = stream
            .write_all(&encode_frame(msg::AUTH_RESULT, &[protocol::AUTH_FAIL])?)
            .await;
        bail!("authentication failed (AUTH_RESULT=0x01)");
    }
    stream
        .write_all(&encode_frame(msg::AUTH_RESULT, &[protocol::AUTH_OK])?)
        .await
        .context("send AUTH_RESULT")?;
    println!("[pc] client {peer} authenticated (HMAC-SHA256, 32-byte PSK)");
    // A controller proved possession of the PSK: immediately take over from
    // any lingering previous session and mark the target as paired.
    let (session_id, mut active_rx) = active_session.claim();
    shared.set_paired(true);

    let mut wire = Wire {
        stream,
        parser: FrameParser::new(),
        pending: std::collections::VecDeque::new(),
        encrypted: false,
        keys: None,
        tx_seq: 0,
        rx_seq: 0,
        raw: Vec::new(),
        psk,
        nonce,
        kbd_enabled: false,
        mouse_enabled: false,
    };
    // Input backend creation is a host-side step, not part of the protocol:
    // make a failure unambiguous in the log/tray instead of letting it look
    // like a handshake problem. `preflight_input()` normally catches this at
    // startup; a later failure means e.g. the uinput device count is exhausted.
    // Input backend creation is a host-side step, not part of the protocol:
    // make a failure unambiguous in the log/tray instead of letting it look
    // like a handshake problem. `preflight_input()` normally catches this at
    // startup; a later failure means e.g. the uinput device count is exhausted.
    let mut injector: Box<dyn ReportSink> = match mode {
        InjectMode::Real => match platform::Injector::new(smooth) {
            Ok(injector) => Box::new(injector),
            Err(e) => {
                let reason = format!("create input injector: {e:#}");
                shared.mutate(|st| st.last_event = format!("输入注入不可用：{reason}"));
                return Err(anyhow!(reason));
            }
        },
        InjectMode::CountOnly => Box::new(CountOnlyInjector::default()),
    };
    let mut ping_count: u64 = 0;
    let mut last_ping: Option<std::time::Instant> = None;
    let result: Result<()>;
    let mut last_stat = Instant::now();
    let mut stat_kbd = 0u64;
    let mut stat_mouse = 0u64;
    let mut last_mouse_at: Option<Instant> = None;
    let mut mouse_max_gap_ms: u64 = 0;
    let mut mouse_gaps_over_50: u64 = 0;
    let mut mouse_max_step: i32 = 0;

    loop {
        let frame = tokio::select! {
            biased;
            _ = wait_superseded(&mut active_rx, session_id) => {
                println!("[pc] session {peer} superseded by a new authenticated session");
                result = Ok(());
                break;
            }
            _ = shared.shutdown_requested() => {
                result = Ok(());
                break;
            }
            res = wire.next_frame() => match res {
                Ok(f) => f,
                Err(e) => {
                    result = Err(e);
                    break;
                }
            },
        };
        let (ftype, payload) = frame;
        if last_stat.elapsed() >= Duration::from_millis(2000) {
            let k = injector.kbd_reports();
            let m = injector.mouse_reports();

            if k != stat_kbd || m != stat_mouse {
                println!(
                    "[pc] ~2s stats: kbd +{} mouse +{} max_gap={}ms gaps>50ms={} max_step={} (total kbd={k} mouse={m})",
                    k - stat_kbd,
                    m - stat_mouse,
                    mouse_max_gap_ms,
                    mouse_gaps_over_50,
                    mouse_max_step
                );
            }
            mouse_max_gap_ms = 0;
            mouse_gaps_over_50 = 0;
            mouse_max_step = 0;
            shared.session_counters(peer_str, k, m);
            stat_kbd = k;
            stat_mouse = m;
            last_stat = Instant::now();
        }
        match ftype {
            msg::CRYPTO_REQUEST => {
                if wire.encrypted || payload != [protocol::CRYPTO_MODE_CHACHA20_POLY1305] {
                    result = Err(anyhow!("protocol violation: bad CRYPTO_REQUEST"));
                    break;
                }
                if !wire.parser.is_empty() {
                    result = Err(anyhow!(
                        "protocol violation: data pipelined before CRYPTO_ACCEPT"
                    ));
                    break;
                }
                let keys = derive_session_keys(&wire.psk, &wire.nonce);
                wire.nonce.fill(0);
                if let Err(e) = wire
                    .send_plain(
                        msg::CRYPTO_ACCEPT,
                        &[protocol::CRYPTO_MODE_CHACHA20_POLY1305],
                    )
                    .await
                {
                    result = Err(e);
                    break;
                }
                wire.keys = Some(keys);
                wire.encrypted = true;
                wire.tx_seq = 0;
                wire.rx_seq = 0;
                wire.raw.clear();
                shared.session_update(peer_str, |s| s.encrypted = true);
                println!("[pc] client {peer} switched to encrypted transport (ChaCha20-Poly1305)");
            }
            msg::DEV_CONFIG => {
                if payload.len() != 1 || payload[0] & !CONFIG_MASK != 0 {
                    result = Err(anyhow!("protocol violation: bad DEV_CONFIG"));
                    break;
                }
                let cfg = payload[0];
                wire.kbd_enabled = cfg & CONFIG_KEYBOARD != 0;
                wire.mouse_enabled = cfg & CONFIG_MOUSE != 0;
                if !wire.kbd_enabled {
                    injector.cancel_text();
                    injector.release_keyboard();
                }
                if !wire.mouse_enabled {
                    injector.release_mouse();
                }
                shared.session_update(peer_str, |s| {
                    s.kbd = wire.kbd_enabled;
                    s.mouse = wire.mouse_enabled;
                });
                println!(
                    "[pc] DEV_CONFIG keyboard={} mouse={}",
                    if wire.kbd_enabled { "on" } else { "off" },
                    if wire.mouse_enabled { "on" } else { "off" }
                );
            }
            msg::KBD_REPORT => {
                if payload.len() != 8 {
                    result = Err(anyhow!("protocol violation: bad KBD_REPORT length"));
                    break;
                }
                if wire.kbd_enabled {
                    let mut report = [0u8; 8];
                    report.copy_from_slice(&payload);
                    let marker = report[1];
                    report[1] = 0;
                    if marker == 0x02 {
                        injector.keyboard_text(&report);
                    } else {
                        injector.keyboard(&report);
                    }
                }
                shared.note_input();
            }
            msg::MOUSE_REPORT => {
                if payload.len() != 7 {
                    result = Err(anyhow!("protocol violation: bad MOUSE_REPORT length"));
                    break;
                }
                let now = Instant::now();
                if let Some(prev) = last_mouse_at.replace(now) {
                    let gap = now.saturating_duration_since(prev).as_millis() as u64;
                    mouse_max_gap_ms = mouse_max_gap_ms.max(gap);
                    if gap > 50 {
                        mouse_gaps_over_50 += 1;
                    }
                }
                let dx = i16::from_le_bytes([payload[1], payload[2]]).unsigned_abs() as i32;
                let dy = i16::from_le_bytes([payload[3], payload[4]]).unsigned_abs() as i32;
                mouse_max_step = mouse_max_step.max(dx.max(dy));
                if wire.mouse_enabled {
                    let mut report = [0u8; 7];
                    report.copy_from_slice(&payload);
                    injector.mouse(&report);
                }
                shared.note_input();
            }
            msg::PING => {
                if payload.len() != 8 {
                    result = Err(anyhow!("protocol violation: bad PING length"));
                    break;
                }
                if let Some(prev) = last_ping.replace(std::time::Instant::now()) {
                    let _ = prev;
                }
                ping_count += 1;
                if let Err(e) = wire.send_frame(msg::PONG, &payload).await {
                    result = Err(e);
                    break;
                }
            }
            msg::AUTH_RESPONSE
            | msg::AUTH_CHALLENGE
            | msg::AUTH_RESULT
            | msg::KBD_LED
            | msg::PONG
            | msg::CRYPTO_ACCEPT
            | msg::ENCRYPTED => {
                result = Err(anyhow!(
                    "protocol violation: unexpected frame type 0x{ftype:02x} from client"
                ));
                break;
            }
            _ => {
                result = Err(anyhow!(
                    "protocol violation: unknown frame type 0x{ftype:02x}"
                ));
                break;
            }
        }
    }

    injector.release_all();
    println!(
        "[pc] session {peer} ended: {:?} (pings={ping_count}, kbd_reports={}, mouse_reports={})",
        result
            .as_ref()
            .err()
            .map(|e| e.to_string())
            .unwrap_or_else(|| "closed cleanly".into()),
        injector.kbd_reports(),
        injector.mouse_reports()
    );
    result
}

/// Verifies the platform input backend before the listener starts. On Linux
/// this is `/dev/uinput`: without write access every session would authenticate
/// and then be dropped at once, which controllers can only report as the host
/// closing the connection during the handshake. `--no-inject` deliberately
/// skips this (nothing will be injected).
fn preflight_input(mode: InjectMode) -> Result<()> {
    match mode {
        InjectMode::CountOnly => {
            println!(
                "[pc] WARNING: --no-inject: reports are validated and counted but never injected"
            );
            return Ok(());
        }
        InjectMode::Real => {}
    }
    #[cfg(target_os = "linux")]
    {
        crate::uinput::probe().context("Linux input backend /dev/uinput is not usable")?;
        println!("[pc] /dev/uinput writable (virtual keyboard + mouse are created per session)");
        println!(
            "[pc] Unicode text backends: {}",
            crate::uinput::unicode_backend_summary()
        );
    }
    Ok(())
}

pub async fn run(
    port: u16,
    name: &str,
    psk: [u8; PSK_LEN],
    smooth: bool,
    mode: InjectMode,
    shared: Arc<TargetShared>,
) -> Result<()> {
    let name = sanitize_name(name);
    println!(
        "[pc] pointer motion smoothing: {}",
        if smooth {
            "on (8 ms pump, buttons/wheels immediate)"
        } else {
            "off (1:1 immediate)"
        }
    );
    // A target that authenticates a client and then drops it is worse than one
    // that refuses to start: fail fast and say why (tray status + log).
    if let Err(e) = preflight_input(mode) {
        let reason = format!("{e:#}");
        shared.mutate(|st| {
            st.listening = false;
            st.last_event = format!("输入注入不可用：{reason}");
        });
        return Err(e);
    }
    // UDP discovery responder (non-fatal if the port is busy).
    let reply = format!("WHID-DISC/1 name={name} port={port} bus=virtual proto=1 enc=1\n");
    match tokio::net::UdpSocket::bind(("0.0.0.0", DISC_PORT)).await {
        Ok(sock) => {
            tokio::spawn(async move {
                let mut buf = [0u8; 256];
                loop {
                    match sock.recv_from(&mut buf).await {
                        Ok((n, src)) => {
                            let msg = &buf[..n];
                            let mut trimmed = msg;
                            if let Some(s) = trimmed.strip_suffix(b"\n") {
                                trimmed = s;
                            }
                            if let Some(s) = trimmed.strip_suffix(b"\r") {
                                trimmed = s;
                            }
                            if trimmed == DISC_PROBE {
                                let _ = sock.send_to(reply.as_bytes(), src).await;
                            }
                        }
                        Err(e) => {
                            eprintln!("[pc] discovery recv error: {e}");
                            break;
                        }
                    }
                }
            });
            println!("[pc] UDP discovery responder on 0.0.0.0:{DISC_PORT} (name={name})");
            shared.mutate(|st| st.discovery_ok = true);
        }
        Err(e) => {
            eprintln!("[pc] WARN: cannot bind UDP {DISC_PORT} discovery responder: {e}");
            shared.mutate(|st| st.discovery_ok = false);
        }
    }

    let listener = TcpListener::bind(("0.0.0.0", port))
        .await
        .with_context(|| format!("bind TCP 0.0.0.0:{port}"))?;
    println!("[pc] wifihid PC target listening on 0.0.0.0:{port} (Wire Protocol v1, plaintext + ChaCha20-Poly1305)");
    shared.mutate(|st| {
        st.listening = true;
        st.last_event = format!("监听 0.0.0.0:{port}");
    });
    let (uri, addr_display, psk_fp) = {
        let st = shared.snapshot();
        if let Some(ip) = &st.ip {
            (st.uri, format!("{ip}:{port}"), st.psk_fingerprint)
        } else if let Some(ip) = local_ipv4() {
            let mut hex = String::with_capacity(64);
            for b in psk {
                hex.push_str(&format!("{b:02x}"));
            }
            (
                format!("wifihid://{ip}:{port}/?psk={hex}&bus=virtual&enc=1"),
                format!("{ip}:{port}"),
                st.psk_fingerprint,
            )
        } else {
            (st.uri, format!("0.0.0.0:{port}"), st.psk_fingerprint)
        }
    };
    // Never print the plaintext PSK URI to logs; the tray QR window holds it.
    println!("[pc] target ready on {addr_display} (psk fingerprint: {psk_fp})");
    {
        let shared = Arc::clone(&shared);
        tokio::spawn(async move {
            // Keep the status URI in sync if the LAN address was unknown at startup.
            shared.mutate(|st| {
                if st.ip.is_none() {
                    st.uri = uri;
                }
            });
        });
    }

    let conn_limit = Arc::new(Semaphore::new(MAX_CONCURRENT_CONNECTIONS));
    let active_session = Arc::new(ActiveSession::new());

    loop {
        tokio::select! {
            _ = shared.shutdown_requested() => {
                println!("[pc] shutdown requested; stopping target");
                break;
            }
            res = listener.accept() => {
                let (stream, peer) = res.context("accept")?;
                let permit = match Arc::clone(&conn_limit).try_acquire_owned() {
                    Ok(p) => p,
                    Err(_) => {
                        println!("[pc] rejecting {peer}: concurrent connection limit ({MAX_CONCURRENT_CONNECTIONS}) reached");
                        drop(stream);
                        continue;
                    }
                };
                println!("[pc] client {peer} connected");
                // Serve each session concurrently so a newly authenticated
                // controller can take over immediately without waiting for an
                // idle timeout.
                let shared = Arc::clone(&shared);
                let active_session = Arc::clone(&active_session);
                tokio::spawn(async move {
                    if let Err(e) = handle_connection(
                        stream,
                        psk,
                        peer,
                        smooth,
                        mode,
                        shared,
                        active_session,
                        permit,
                    )
                    .await
                    {
                        // stdout (not stderr): in the tray exe both streams share
                        // one log file and stdout lines are written atomically,
                        // so per-session errors never interleave mid-line.
                        println!("[pc] session {peer} error: {e:#}");
                    }
                });
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn count_only_sink_counts_without_injecting() {
        let mut sink = CountOnlyInjector::default();
        sink.keyboard(&[0x02, 0, 0x04, 0, 0, 0, 0, 0]);
        sink.mouse(&[0x01, 3, 0, 0xFE, 0xFF, 1, 0]);
        assert_eq!(sink.kbd_reports(), 1);
        assert_eq!(sink.mouse_reports(), 1);
        sink.release_all();
        assert_eq!((sink.kbd_reports(), sink.mouse_reports()), (1, 1));
    }

    #[test]
    fn active_session_claims_keep_the_newest_session() {
        let session = Arc::new(ActiveSession::new());
        let handles: Vec<_> = (0..16)
            .map(|_| {
                let session = Arc::clone(&session);
                std::thread::spawn(move || {
                    let (id, mut rx) = session.claim();
                    let seen = *rx.borrow_and_update();
                    (id, seen)
                })
            })
            .collect();
        let claims: Vec<(u64, u64)> = handles
            .into_iter()
            .map(|handle| handle.join().expect("claim thread"))
            .collect();
        let newest = claims.iter().map(|(id, _)| *id).max().expect("claims");
        let mut rx = session.tx.subscribe();
        assert_eq!(*rx.borrow_and_update(), newest);
        for (id, seen) in claims {
            // A lower concurrent claim must never lower the active id; it sees
            // the newer one and is superseded instead.
            assert!(seen >= id, "claim {id} observed {seen}");
        }
    }

    #[test]
    fn sanitize_discovery_name() {
        assert_eq!(sanitize_name("My PC-01"), "My-PC-01");
        assert_eq!(sanitize_name("  "), "PC");
        assert_eq!(sanitize_name("A/B"), "AB");
    }

    #[test]
    fn lan_ipv4_scoring_prefers_wifi_over_vpn_and_wsl() {
        let wifi = ipv4_score(
            "WLAN Intel(R) Wi-Fi 6 AX201",
            "192.168.2.204".parse().unwrap(),
            24,
        );
        let ssr = ipv4_score("SSRDOG", "172.19.0.1".parse().unwrap(), 30);
        let wsl = ipv4_score(
            "vEthernet (WSL) Hyper-V Virtual Ethernet Adapter",
            "172.25.144.1".parse().unwrap(),
            20,
        );
        let eth10 = ipv4_score("eth0", "10.0.0.5".parse().unwrap(), 24);
        let docker = ipv4_score("docker0", "172.17.0.1".parse().unwrap(), 16);
        let ll = ipv4_score("Ethernet", "169.254.33.47".parse().unwrap(), 16);
        assert!(wifi > ssr, "wifi {wifi} vs vpn {ssr}");
        assert!(wifi > wsl, "wifi {wifi} vs wsl {wsl}");
        assert!(wifi > eth10, "wifi {wifi} vs 10/8 {eth10}");
        assert!(
            wifi > docker && docker >= wsl && docker < 0,
            "docker {docker} wsl {wsl}"
        );
        assert!(wifi > 0 && ssr < 0, "wifi {wifi} ssr {ssr}");
        assert!(ll < ssr, "link-local {ll}");
        assert!(local_ipv4().is_some(), "host has a usable IPv4 address");
    }

    #[test]
    fn hid_usage_to_scan_table() {
        assert_eq!(usage_to_scan(0x04), Some((0x1E, false))); // A
        assert_eq!(usage_to_scan(0x12), Some((0x18, false))); // O
        assert_eq!(usage_to_scan(0x28), Some((0x1C, false))); // Enter
        assert_eq!(usage_to_scan(0xE1), Some((0x2A, false))); // LShift
        assert_eq!(usage_to_scan(0xE3), Some((0x5B, true))); // LGUI
        assert_eq!(usage_to_scan(0x4F), Some((0x4D, true))); // Right arrow (extended)
        assert_eq!(usage_to_scan(0x65), Some((0x5D, true))); // Application
    }
}
