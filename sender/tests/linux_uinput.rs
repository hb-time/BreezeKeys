//! Kernel-level loopback test for the Linux target drivers:
//! real `wifihid-sender serve` (`/dev/uinput`) + real `type` / `mouse` clients,
//! asserting the evdev events read back from `/dev/input/eventN`.
//!
//! Needs root (to open `/dev/uinput` and read `/dev/input/event*`); when not
//! root the test prints a skip notice and returns.

#![cfg(target_os = "linux")]

use std::fs::OpenOptions;
use std::io::Read;
use std::os::fd::AsRawFd;
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

const PSK_HEX: &str = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

const EV_SYN: u16 = 0;
const EV_KEY: u16 = 1;
const EV_REL: u16 = 2;
const REL_X: u16 = 0;
const REL_Y: u16 = 1;
const KEY_A: u16 = 30;
const KEY_LEFTSHIFT: u16 = 42;
const BTN_LEFT: u16 = 0x110;

fn uinput_writable() -> bool {
    // Root or a member of the `input` group (udev rule from the .deb/install.sh).
    std::fs::OpenOptions::new()
        .write(true)
        .open("/dev/uinput")
        .is_ok()
}

fn free_port() -> u16 {
    let l = std::net::TcpListener::bind("127.0.0.1:0").expect("bind ephemeral");
    l.local_addr().unwrap().port()
}

fn wait_for<F: Fn() -> bool>(timeout_ms: u64, pred: F) -> bool {
    let start = Instant::now();
    while start.elapsed() < Duration::from_millis(timeout_ms) {
        if pred() {
            return true;
        }
        std::thread::sleep(Duration::from_millis(20));
    }
    pred()
}

/// All `event*` nodes backed by a `BreezeKeys Virtual Input` device. The desktop
/// tray app or another test target may own devices too, so captures track the
/// devices present *before* the session and attach to the newly created one.
fn breeze_devices() -> Vec<String> {
    let mut found = Vec::new();
    let Ok(entries) = std::fs::read_dir("/sys/class/input") else {
        return found;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        if !name.starts_with("event") {
            continue;
        }
        if let Ok(content) = std::fs::read_to_string(entry.path().join("device/name")) {
            if content.trim() == "BreezeKeys Virtual Input" {
                found.push(name);
            }
        }
    }
    found
}

/// Starts a thread that waits for the `BreezeKeys Virtual Input` event node
/// belonging to the session this test is about to start, reads it in
/// non-blocking mode until `stop` is set and returns the decoded
/// `(type, code, value)` tuples.
fn start_capture() -> (
    Arc<AtomicBool>,
    std::thread::JoinHandle<Vec<(u16, u16, i32)>>,
) {
    let stop = Arc::new(AtomicBool::new(false));
    let stop_thread = Arc::clone(&stop);
    let baseline = breeze_devices();
    let handle = std::thread::spawn(move || {
        let mut events = Vec::new();
        let new_device = || breeze_devices().into_iter().find(|d| !baseline.contains(d));
        let name = match wait_for(5000, || new_device().is_some()) {
            true => new_device().unwrap(),
            false => return events,
        };
        let path = format!("/dev/input/{name}");
        let mut file = loop {
            match OpenOptions::new().read(true).open(&path) {
                Ok(f) => break f,
                Err(_) if !stop_thread.load(Ordering::Relaxed) => {
                    std::thread::sleep(Duration::from_millis(5))
                }
                Err(e) => panic!("open {path}: {e}"),
            }
        };
        let fd = file.as_raw_fd();
        unsafe {
            let flags = libc::fcntl(fd, libc::F_GETFL);
            libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK);
        }
        let mut buf = [0u8; 24 * 128];
        while !stop_thread.load(Ordering::Relaxed) {
            match file.read(&mut buf) {
                Ok(n) if n > 0 => {
                    for chunk in buf[..n].chunks_exact(24) {
                        let type_ = u16::from_ne_bytes([chunk[16], chunk[17]]);
                        let code = u16::from_ne_bytes([chunk[18], chunk[19]]);
                        let value =
                            i32::from_ne_bytes([chunk[20], chunk[21], chunk[22], chunk[23]]);
                        events.push((type_, code, value));
                    }
                }
                _ => std::thread::sleep(Duration::from_millis(2)),
            }
        }
        events
    });
    (stop, handle)
}

fn find(haystack: &[(u16, u16, i32)], ev: (u16, u16, i32)) -> Option<usize> {
    haystack.iter().position(|e| *e == ev)
}

fn run_client(bin: &str, args: &[&str]) -> String {
    let out = Command::new(bin)
        .args(args)
        .stdin(Stdio::null())
        .output()
        .expect("run client");
    let stdout = String::from_utf8_lossy(&out.stdout).to_string();
    let stderr = String::from_utf8_lossy(&out.stderr).to_string();
    assert!(
        out.status.success(),
        "client {args:?} failed: {}\nstdout:\n{stdout}\nstderr:\n{stderr}",
        out.status
    );
    stdout
}

struct Target {
    child: Child,
}

impl Target {
    fn start(bin: &str, port: u16) -> Self {
        let mut child = Command::new(bin)
            .args([
                "--psk-hex",
                PSK_HEX,
                "serve",
                "--port",
                &port.to_string(),
                "--name",
                "WSL-Uinput",
                "--no-tray",
            ])
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .expect("spawn target");
        let stdout = child.stdout.take().unwrap();
        let mut reader = std::io::BufReader::new(stdout);
        use std::io::BufRead;
        let mut listening = false;
        let start = Instant::now();
        while start.elapsed() < Duration::from_secs(5) {
            let mut line = String::new();
            if reader.read_line(&mut line).unwrap_or(0) == 0 {
                break;
            }
            if line.contains("listening on 0.0.0.0") {
                listening = true;
                break;
            }
        }
        assert!(listening, "target did not start listening");
        // Drain remaining stdout in the background so the target never blocks.
        std::thread::spawn(move || {
            let mut sink = String::new();
            while reader.read_line(&mut sink).map(|n| n > 0).unwrap_or(false) {
                sink.clear();
            }
        });
        Self { child }
    }
}

impl Drop for Target {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

#[test]
fn preflight_probe_reports_uinput_access() {
    // Startup preflight: as root (or with the udev rule) the probe must succeed;
    // without write access it must fail with the actionable udev/group hint,
    // which is what turns a silent "connection closed during handshake" into a
    // diagnosable startup error.
    match wifihid_sender::uinput::probe() {
        Ok(()) => {} // writable: sessions can create the virtual devices
        Err(e) => {
            let text = format!("{e:#}");
            assert!(
                text.contains("/dev/uinput"),
                "probe error should name the device: {text}"
            );
            assert!(
                text.contains("udev") && text.contains("usermod -aG input"),
                "probe error should carry the fix: {text}"
            );
        }
    }
}

#[test]
fn linux_uinput_injects_real_keyboard_and_mouse_events() {
    if !uinput_writable() {
        eprintln!(
            "SKIP uinput loopback test: /dev/uinput not writable \
             (run as root or install the udev rule + join the input group)"
        );
        return;
    }
    if !std::path::Path::new("/dev/uinput").exists() {
        eprintln!("SKIP uinput loopback test: /dev/uinput not present");
        return;
    }
    let bin = env!("CARGO_BIN_EXE_wifihid-sender");
    let port = free_port();
    // Devices owned by other running targets (e.g. the desktop tray app).
    let baseline_devices = breeze_devices().len();
    let _target = Target::start(bin, port);
    let uri = format!("wifihid://127.0.0.1:{port}/?psk={PSK_HEX}&bus=virtual&enc=1");

    // ---- keyboard: type "aA" → KEY_A + KEY_LEFTSHIFT press/release ----
    let (stop, capture) = start_capture();
    let out = run_client(
        bin,
        &[
            "--uri",
            &uri,
            "type",
            "--text",
            "aA",
            "--settle-ms",
            "700",
            "--hold-ms",
            "30",
            "--gap-ms",
            "30",
        ],
    );
    std::thread::sleep(Duration::from_millis(120));
    stop.store(true, Ordering::Relaxed);
    let events = capture.join().expect("keyboard capture thread");
    println!(
        "[test] keyboard evdev events ({} total): {:?}",
        events.len(),
        events
    );
    assert!(out.contains("type"), "client output: {out}");
    let nth = |ev: (u16, u16, i32), n: usize| -> usize {
        events
            .iter()
            .enumerate()
            .filter(|(_, e)| **e == ev)
            .map(|(i, _)| i)
            .nth(n)
            .unwrap_or_else(|| panic!("missing occurrence #{n} of {ev:?} in {events:?}"))
    };
    // Observed full-state report sequence for "aA": a↓ a↑, Shift↓+A↓, Shift↑+A↑
    // (the client releases the modifier before the key on release).
    let a1_down = nth((EV_KEY, KEY_A, 1), 0);
    let a1_up = nth((EV_KEY, KEY_A, 0), 0);
    let shift_down = nth((EV_KEY, KEY_LEFTSHIFT, 1), 0);
    let a2_down = nth((EV_KEY, KEY_A, 1), 1);
    let shift_up = nth((EV_KEY, KEY_LEFTSHIFT, 0), 0);
    let a2_up = nth((EV_KEY, KEY_A, 0), 1);
    assert!(
        a1_down < a1_up && a1_up < shift_down && shift_down < a2_down && a2_down < shift_up && shift_up < a2_up,
        "events out of order: a1 {a1_down}->{a1_up}, shift↓ {shift_down}, a2 {a2_down}->{a2_up}, shift↑ {shift_up}; all={events:?}"
    );
    assert!(
        events.iter().any(|e| *e == (EV_SYN, 0, 0)),
        "EV_SYN reports present"
    );
    assert!(
        wait_for(2000, || breeze_devices().len() <= baseline_devices),
        "uinput device not destroyed after type session"
    );

    // ---- mouse: square with click → REL_X/REL_Y + BTN_LEFT press/release ----
    let (stop, capture) = start_capture();
    let out = run_client(
        bin,
        &[
            "--uri",
            &uri,
            "mouse",
            "--side",
            "40",
            "--step-px",
            "20",
            "--step-ms",
            "10",
            "--settle-ms",
            "600",
            "--click",
        ],
    );
    std::thread::sleep(Duration::from_millis(200));
    stop.store(true, Ordering::Relaxed);
    let events = capture.join().expect("mouse capture thread");
    println!(
        "[test] mouse evdev events ({} total): {:?}",
        events.len(),
        events
    );
    assert!(out.contains("mouse"), "client output: {out}");
    let rel_x: Vec<i32> = events
        .iter()
        .filter(|e| e.0 == EV_REL && e.1 == REL_X)
        .map(|e| e.2)
        .collect();
    let rel_y: Vec<i32> = events
        .iter()
        .filter(|e| e.0 == EV_REL && e.1 == REL_Y)
        .map(|e| e.2)
        .collect();
    let sum_abs: i32 = rel_x.iter().chain(rel_y.iter()).map(|v| v.abs()).sum();
    println!("[test] REL_X={rel_x:?} REL_Y={rel_y:?} sum_abs={sum_abs}");
    assert!(
        !rel_x.is_empty() && !rel_y.is_empty(),
        "relative motion events missing"
    );
    assert!(
        rel_x.iter().any(|v| *v > 0) && rel_x.iter().any(|v| *v < 0),
        "square must move right and left: {rel_x:?}"
    );
    assert!(
        rel_y.iter().any(|v| *v > 0) && rel_y.iter().any(|v| *v < 0),
        "square must move down and up: {rel_y:?}"
    );
    assert!(
        (120..=176).contains(&sum_abs),
        "square perimeter ~160 px, got {sum_abs}"
    );
    // Default smoothing (8 ms pump, 55% per tick) splits each 20 px step.
    assert!(
        rel_x.len() + rel_y.len() >= 8,
        "expected smoothed motion pulses, got {} events",
        rel_x.len() + rel_y.len()
    );
    let btn_down = find(&events, (EV_KEY, BTN_LEFT, 1)).expect("BTN_LEFT press");
    let btn_up = find(&events, (EV_KEY, BTN_LEFT, 0)).expect("BTN_LEFT release");
    assert!(btn_down < btn_up, "click press before release");
    assert!(
        events.iter().any(|e| *e == (EV_SYN, 0, 0)),
        "EV_SYN reports present"
    );
    assert!(
        wait_for(2000, || breeze_devices().len() <= baseline_devices),
        "uinput device not destroyed after mouse session"
    );
    println!("[test] uinput loopback OK: keyboard (incl. Shift+a→A) and mouse (REL + BTN_LEFT click) verified on real evdev node");
}
