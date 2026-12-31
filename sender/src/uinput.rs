//! Linux target input injection: a virtual keyboard + mouse created through
//! `/dev/uinput` (evdev). No X11/Wayland dependency — events go straight into
//! the kernel input subsystem, so they work in terminals, X11, Wayland and
//! nested compositors alike.
//!
//! Behavior mirrors the Windows `SendInput` injector in `receiver.rs`:
//!   * full-state 8-byte boot keyboard reports are diffed into EV_KEY events;
//!   * a software typematic repeat pump (500 ms delay, 33 ms period, EV_KEY
//!     value 2) repeats the newest held non-modifier key (the virtual device
//!     does not advertise EV_REP, so the kernel does not double-repeat);
//!   * mouse buttons / wheels are emitted immediately, relative motion can be
//!     smoothed through a 125 Hz pump (8 ms tick, 80% of the pending delta);
//!   * dropping the injector releases everything, stops the pumps and destroys
//!     the uinput device.

use std::fs::{File, OpenOptions};
use std::io::Write;
use std::os::fd::AsRawFd;
use std::process::Command;
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use anyhow::{anyhow, Result};

use crate::keymap::{char_to_usage, usage_to_evdev};

const EV_SYN: u16 = 0x00;
const EV_KEY: u16 = 0x01;
const EV_REL: u16 = 0x02;
const SYN_REPORT: u16 = 0;

const REL_X: u16 = 0;
const REL_Y: u16 = 1;
const REL_HWHEEL: u16 = 6;
const REL_WHEEL: u16 = 8;

const BTN_LEFT: u16 = 0x110;
const BTN_RIGHT: u16 = 0x111;
const BTN_MIDDLE: u16 = 0x112;
const BTN_SIDE: u16 = 0x113;
const BTN_EXTRA: u16 = 0x114;

const BUS_USB: u16 = 0x03;
const UINPUT_IOCTL_BASE: u32 = b'U' as u32;

const fn ioc(dir: u32, nr: u32, size: usize) -> libc::c_ulong {
    ((dir << 30) | ((size as u32) << 16) | (UINPUT_IOCTL_BASE << 8) | nr) as libc::c_ulong
}

const UI_DEV_CREATE: libc::c_ulong = ioc(0, 1, 0);
const UI_DEV_DESTROY: libc::c_ulong = ioc(0, 2, 0);
const UI_SET_EVBIT: libc::c_ulong = ioc(1, 100, 4);
const UI_SET_KEYBIT: libc::c_ulong = ioc(1, 101, 4);
const UI_SET_RELBIT: libc::c_ulong = ioc(1, 102, 4);
const UI_DEV_SETUP: libc::c_ulong = ioc(1, 3, std::mem::size_of::<UinputSetup>());

#[repr(C)]
struct InputId {
    bustype: u16,
    vendor: u16,
    product: u16,
    version: u16,
}

#[repr(C)]
struct UinputSetup {
    id: InputId,
    name: [u8; 80],
    ff_effects_max: u32,
}

/// An event batch sink: real uinput device or an in-memory fake for tests.
pub trait EventWriter: Send {
    fn write_events(&mut self, events: &[(u16, u16, i32)]) -> std::io::Result<()>;
}

/// Real `/dev/uinput` device. Dropping it destroys the virtual input device.
pub struct UinputDevice {
    file: File,
    created: bool,
}

pub fn event_device_name() -> &'static str {
    "BreezeKeys Virtual Input"
}

/// Command hint shown when `/dev/uinput` is not writable for the current user.
pub const UINPUT_HINT: &str = "install the udev rule and join the input group, then re-login:\n  \
     sudo install -m 644 packaging/linux/60-uinput-wifihid.rules /etc/udev/rules.d/\n  \
     sudo udevadm control --reload-rules && sudo udevadm trigger\n  \
     sudo usermod -aG input $USER";

fn access_error(e: &std::io::Error) -> anyhow::Error {
    anyhow!("cannot open /dev/uinput: {e}\n{UINPUT_HINT}")
}

/// Startup capability probe. Only checks that `/dev/uinput` can be opened
/// write-only: it must not create a device, otherwise every launch would
/// register (and destroy) a ghost keyboard/mouse in the input tree. This turns
/// a missing udev rule / `input` group membership into a clear startup error,
/// instead of a session that authenticates and is then dropped at once (which
/// controllers can only report as the host closing the connection during the
/// handshake).
pub fn probe() -> Result<()> {
    OpenOptions::new()
        .write(true)
        .open("/dev/uinput")
        .map(|_| ())
        .map_err(|e| access_error(&e))
}

fn keybit_codes() -> Vec<u16> {
    let mut codes: Vec<u16> = Vec::new();
    for usage in (0x04u8..=0x65).chain(0xE0u8..=0xE7) {
        if let Some(code) = usage_to_evdev(usage) {
            let code = code as u16;
            if !codes.contains(&code) {
                codes.push(code);
            }
        }
    }
    for code in [BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA] {
        if !codes.contains(&code) {
            codes.push(code);
        }
    }
    codes.sort_unstable();
    codes
}

fn set_bit(fd: libc::c_int, request: libc::c_ulong, bit: libc::c_ulong, what: &str) -> Result<()> {
    let rc = unsafe { libc::ioctl(fd, request as _, bit) };
    if rc < 0 {
        return Err(anyhow!(
            "uinput {what} failed: {}",
            std::io::Error::last_os_error()
        ));
    }
    Ok(())
}

impl UinputDevice {
    /// Opens `/dev/uinput`, configures a combined keyboard + relative mouse
    /// device and creates it. Requires root or a udev rule granting access:
    /// `KERNEL=="uinput", SUBSYSTEM=="misc", MODE="0660", GROUP="input"`.
    pub fn open() -> Result<Self> {
        let file = OpenOptions::new()
            .write(true)
            .open("/dev/uinput")
            .map_err(|e| access_error(&e))?;
        let fd = file.as_raw_fd();
        set_bit(
            fd,
            UI_SET_EVBIT,
            EV_KEY as libc::c_ulong,
            "UI_SET_EVBIT(EV_KEY)",
        )?;
        set_bit(
            fd,
            UI_SET_EVBIT,
            EV_REL as libc::c_ulong,
            "UI_SET_EVBIT(EV_REL)",
        )?;
        set_bit(
            fd,
            UI_SET_EVBIT,
            EV_SYN as libc::c_ulong,
            "UI_SET_EVBIT(EV_SYN)",
        )?;
        for code in keybit_codes() {
            set_bit(fd, UI_SET_KEYBIT, code as libc::c_ulong, "UI_SET_KEYBIT")?;
        }
        for rel in [REL_X, REL_Y, REL_WHEEL, REL_HWHEEL] {
            set_bit(fd, UI_SET_RELBIT, rel as libc::c_ulong, "UI_SET_RELBIT")?;
        }
        let mut setup = UinputSetup {
            id: InputId {
                bustype: BUS_USB,
                vendor: 0x1209,
                product: 0x0001,
                version: 1,
            },
            name: [0u8; 80],
            ff_effects_max: 0,
        };
        let name = event_device_name().as_bytes();
        setup.name[..name.len()].copy_from_slice(name);
        let rc = unsafe { libc::ioctl(fd, UI_DEV_SETUP as _, &setup) };
        if rc < 0 {
            return Err(anyhow!(
                "uinput UI_DEV_SETUP failed: {}",
                std::io::Error::last_os_error()
            ));
        }
        let rc = unsafe { libc::ioctl(fd, UI_DEV_CREATE as _) };
        if rc < 0 {
            return Err(anyhow!(
                "uinput UI_DEV_CREATE failed: {}",
                std::io::Error::last_os_error()
            ));
        }
        // Give the input core / udev a moment to publish /dev/input/eventN.
        std::thread::sleep(Duration::from_millis(150));
        Ok(Self {
            file,
            created: true,
        })
    }
}

impl EventWriter for UinputDevice {
    fn write_events(&mut self, events: &[(u16, u16, i32)]) -> std::io::Result<()> {
        for &(type_, code, value) in events {
            let mut ev: libc::input_event = unsafe { std::mem::zeroed() };
            ev.type_ = type_;
            ev.code = code;
            ev.value = value;
            let bytes = unsafe {
                std::slice::from_raw_parts(
                    &ev as *const libc::input_event as *const u8,
                    std::mem::size_of::<libc::input_event>(),
                )
            };
            self.file.write_all(bytes)?;
        }
        Ok(())
    }
}

impl Drop for UinputDevice {
    fn drop(&mut self) {
        if self.created {
            unsafe {
                libc::ioctl(self.file.as_raw_fd(), UI_DEV_DESTROY as _);
            }
            self.created = false;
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

struct MotionState {
    pending_x: f32,
    pending_y: f32,
    stop: bool,
}

/// Fraction of the remaining delta applied per 8 ms tick. 0.55 felt smooth but
/// added a long tail on top of Wi-Fi jitter; 0.80 keeps the 125 Hz pump while
/// cutting the visible follow-up latency roughly in half.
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

fn is_modifier(usage: u8) -> bool {
    (0xE0..=0xE7).contains(&usage)
}

const MOUSE_BUTTONS: [(u8, u16); 5] = [
    (1 << 0, BTN_LEFT),
    (1 << 1, BTN_RIGHT),
    (1 << 2, BTN_MIDDLE),
    (1 << 3, BTN_SIDE),
    (1 << 4, BTN_EXTRA),
];

// ---------------------------------------------------------------------------
// Unicode text (KBD_REPORT marker 0x02)
//
// The firmware only uses the marker for non-ASCII BMP code points; uinput can
// only replay keycodes from the active XKB layout, so arbitrary Unicode needs
// a desktop helper. Wayland gets `wtype` (virtual-keyboard protocol), X11 gets
// `xdotool` (XTEST + temporary keysym remap), and both fall back to putting the
// character on the clipboard and synthesising Ctrl+V with our own device.
// ---------------------------------------------------------------------------

const KEY_LEFTCTRL: u16 = 29;
const KEY_V: u16 = 47;

/// Hint printed when neither a typing helper nor a clipboard tool is present.
pub const UNICODE_HINT: &str =
    "install wtype (Wayland) or xdotool (X11) for direct Unicode typing, \
     or wl-clipboard / xclip / xsel for the Ctrl+V clipboard fallback";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum UnicodeBackend {
    Wtype,
    Xdotool,
    WlCopy,
    Xclip,
    Xsel,
}

impl UnicodeBackend {
    fn tool(self) -> &'static str {
        match self {
            UnicodeBackend::Wtype => "wtype",
            UnicodeBackend::Xdotool => "xdotool",
            UnicodeBackend::WlCopy => "wl-copy",
            UnicodeBackend::Xclip => "xclip",
            UnicodeBackend::Xsel => "xsel",
        }
    }

    /// Clipboard backends need a synthesised Ctrl+V after the copy.
    fn is_clipboard(self) -> bool {
        matches!(
            self,
            UnicodeBackend::WlCopy | UnicodeBackend::Xclip | UnicodeBackend::Xsel
        )
    }
}

/// Executable found on PATH (must be a regular file with an execute bit).
fn on_path(program: &str) -> bool {
    use std::os::unix::fs::PermissionsExt;

    let Some(paths) = std::env::var_os("PATH") else {
        return false;
    };
    std::env::split_paths(&paths).any(|dir| {
        let candidate = dir.join(program);
        let Ok(meta) = candidate.metadata() else {
            return false;
        };
        meta.is_file() && meta.permissions().mode() & 0o111 != 0
    })
}

/// Backend preference for a desktop session. On Wayland `xdotool` only reaches
/// XWayland clients, so it is tried last; clipboards work on both compositors
/// when the matching tool is installed.
fn unicode_backend_order(
    wayland: bool,
    x11: bool,
    has: &dyn Fn(&str) -> bool,
) -> Vec<UnicodeBackend> {
    let mut backends = Vec::new();
    if wayland && has("wtype") {
        backends.push(UnicodeBackend::Wtype);
    }
    if !wayland && x11 && has("xdotool") {
        backends.push(UnicodeBackend::Xdotool);
    }
    if wayland && has("wl-copy") {
        backends.push(UnicodeBackend::WlCopy);
    }
    if x11 && has("xclip") {
        backends.push(UnicodeBackend::Xclip);
    }
    if x11 && has("xsel") {
        backends.push(UnicodeBackend::Xsel);
    }
    // XWayland still accepts XTEST for X11 clients when nothing else is around.
    if wayland && x11 && has("xdotool") {
        backends.push(UnicodeBackend::Xdotool);
    }
    backends
}

fn nonempty_env(name: &str) -> bool {
    std::env::var_os(name).is_some_and(|value| !value.is_empty())
}

fn detect_unicode_backends() -> Vec<UnicodeBackend> {
    unicode_backend_order(
        nonempty_env("WAYLAND_DISPLAY"),
        nonempty_env("DISPLAY"),
        &on_path,
    )
}

/// One-line summary for the startup log so users can see whether Chinese text
/// will work before they try it.
pub fn unicode_backend_summary() -> String {
    let backends = detect_unicode_backends();
    if backends.is_empty() {
        format!("none ({UNICODE_HINT})")
    } else {
        backends
            .iter()
            .map(|backend| backend.tool())
            .collect::<Vec<_>>()
            .join(", ")
    }
}

/// Waits for a helper process with a hard timeout; a hung helper is killed so
/// a session teardown can never block indefinitely.
fn wait_child_with_timeout(
    mut child: std::process::Child,
    timeout: Duration,
) -> std::result::Result<bool, String> {
    let deadline = Instant::now() + timeout;
    loop {
        match child.try_wait() {
            Ok(Some(status)) => return Ok(status.success()),
            Ok(None) => {
                if Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    return Err(format!("helper timed out after {} ms", timeout.as_millis()));
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            Err(error) => return Err(error.to_string()),
        }
    }
}

/// Runs a helper program that types the text itself (`wtype` / `xdotool`).
fn run_program(program: &str, args: &[&str], text: &str) -> std::result::Result<bool, String> {
    let child = Command::new(program)
        .args(args)
        .arg(text)
        .stdin(std::process::Stdio::null())
        .spawn()
        .map_err(|error| error.to_string())?;
    wait_child_with_timeout(child, UNICODE_HELPER_TIMEOUT)
}

/// Argument list for a typing helper, or `None` for clipboard backends.
///
/// `wtype -d 0` is rejected with "Invalid sleep time"; the delay must be at
/// least one millisecond, otherwise the backend dies on every character and
/// the injector falls back to the clipboard even on a compositor that
/// implements the virtual-keyboard protocol.
fn unicode_helper_args(backend: UnicodeBackend) -> Option<&'static [&'static str]> {
    match backend {
        UnicodeBackend::Wtype => Some(&["-d", "1", "--"]),
        UnicodeBackend::Xdotool => Some(&["type", "--clearmodifiers", "--delay", "0", "--"]),
        _ => None,
    }
}

/// Runs a helper that types the text itself (`wtype` / `xdotool`).
fn run_unicode_helper(backend: UnicodeBackend, text: &str) -> std::result::Result<bool, String> {
    let Some(args) = unicode_helper_args(backend) else {
        return Err(format!("{} is not a typing helper", backend.tool()));
    };
    run_program(backend.tool(), args, text)
}

/// Puts `text` on the clipboard through the selected tool.
fn set_clipboard(backend: UnicodeBackend, text: &str) -> std::result::Result<bool, String> {
    let args: &[&str] = match backend {
        UnicodeBackend::WlCopy => &[],
        UnicodeBackend::Xclip => &["-selection", "clipboard"],
        UnicodeBackend::Xsel => &["--clipboard", "--input"],
        _ => return Err(format!("{} is not a clipboard tool", backend.tool())),
    };
    let mut child = Command::new(backend.tool())
        .args(args)
        .stdin(std::process::Stdio::piped())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .spawn()
        .map_err(|error| error.to_string())?;
    if let Some(mut stdin) = child.stdin.take() {
        if let Err(error) = stdin.write_all(text.as_bytes()) {
            let _ = child.kill();
            let _ = child.wait();
            return Err(error.to_string());
        }
    }
    wait_child_with_timeout(child, UNICODE_HELPER_TIMEOUT)
}

const UNICODE_COALESCE_WINDOW: Duration = Duration::from_millis(130);
const UNICODE_MAX_SEGMENT_BYTES: usize = 256;
/// Upper bound for waiting on a buffered Unicode segment before a normal
/// keyboard/mouse event, so input ordering is preserved without hanging the
/// session if a desktop helper never returns.
const UNICODE_IDLE_TIMEOUT: Duration = Duration::from_secs(1);
/// Desktop helpers should finish in milliseconds; kill a hung one instead of
/// blocking `Drop` (and therefore the tokio worker) forever.
const UNICODE_HELPER_TIMEOUT: Duration = Duration::from_secs(5);

struct UnicodeState {
    /// Remaining backends in preference order; a failed one is dropped so the
    /// next segment tries the next fallback instead of repeating the error.
    backends: Vec<UnicodeBackend>,
    warned: bool,
    pending: String,
    flush_at: Option<Instant>,
    flush_now: bool,
    /// A segment was taken by the worker and a desktop helper is running.
    inflight: bool,
    stop: bool,
}

fn emit_with(
    out: &Arc<Mutex<Box<dyn EventWriter + Send>>>,
    events: &[(u16, u16, i32)],
) -> std::io::Result<()> {
    match out.lock() {
        Ok(mut w) => w.write_events(events),
        Err(e) => e.into_inner().write_events(events),
    }
}

fn paste_shortcut_with(out: &Arc<Mutex<Box<dyn EventWriter + Send>>>) -> std::io::Result<()> {
    emit_with(
        out,
        &[
            (EV_KEY, KEY_LEFTCTRL, 1),
            (EV_KEY, KEY_V, 1),
            (EV_SYN, SYN_REPORT, 0),
        ],
    )?;
    std::thread::sleep(Duration::from_millis(4));
    emit_with(
        out,
        &[
            (EV_KEY, KEY_V, 0),
            (EV_KEY, KEY_LEFTCTRL, 0),
            (EV_SYN, SYN_REPORT, 0),
        ],
    )?;
    Ok(())
}

fn clipboard_paste_with(
    out: &Arc<Mutex<Box<dyn EventWriter + Send>>>,
    backend: UnicodeBackend,
    text: &str,
) -> std::result::Result<bool, String> {
    if !set_clipboard(backend, text)? {
        return Ok(false);
    }
    std::thread::sleep(Duration::from_millis(25));
    paste_shortcut_with(out)
        .map(|()| true)
        .map_err(|error| format!("Ctrl+V: {error}"))
}

fn type_non_ascii_segment(
    out: &Arc<Mutex<Box<dyn EventWriter + Send>>>,
    unicode: &Arc<(Mutex<UnicodeState>, Condvar)>,
    text: &str,
) {
    let mut failures: Vec<String> = Vec::new();
    loop {
        let backend = {
            let st = match unicode.0.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            if st.stop {
                return;
            }
            st.backends.first().copied()
        };
        let Some(backend) = backend else {
            let mut st = match unicode.0.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            if !st.warned {
                st.warned = true;
                let tried = if failures.is_empty() {
                    String::new()
                } else {
                    format!(" (tried: {})", failures.join(", "))
                };
                eprintln!("[pc] Unicode text input unavailable: no usable Unicode backend; {UNICODE_HINT}{tried}");
            }
            return;
        };
        let result = if backend.is_clipboard() {
            clipboard_paste_with(out, backend, text)
        } else {
            run_unicode_helper(backend, text)
        };
        match result {
            Ok(true) => return,
            Ok(false) => failures.push(format!("{} exited with an error", backend.tool())),
            Err(error) => failures.push(format!("{}: {error}", backend.tool())),
        }
        // Drop the failing backend so later segments try the next fallback.
        let mut st = match unicode.0.lock() {
            Ok(g) => g,
            Err(e) => e.into_inner(),
        };
        st.backends.retain(|&b| b != backend);
    }
}

pub struct Injector {
    out: Arc<Mutex<Box<dyn EventWriter + Send>>>,
    active_keys: Vec<u8>,
    buttons: u8,
    repeat: Arc<(Mutex<RepeatState>, Condvar)>,
    motion: Option<Arc<(Mutex<MotionState>, Condvar)>>,
    unicode: Arc<(Mutex<UnicodeState>, Condvar)>,
    repeat_thread: Option<JoinHandle<()>>,
    motion_thread: Option<JoinHandle<()>>,
    unicode_thread: Option<JoinHandle<()>>,
    pub kbd_reports: u64,
    pub mouse_reports: u64,
}

impl Injector {
    /// Creates the real `/dev/uinput` device and starts the pumps.
    pub fn new(smooth: bool) -> Result<Self> {
        let dev = UinputDevice::open()?;
        Ok(Self::with_writer(Box::new(dev), smooth))
    }

    /// Testable constructor with a custom event sink.
    pub fn with_writer(out: Box<dyn EventWriter + Send>, smooth: bool) -> Self {
        let out = Arc::new(Mutex::new(out));
        let repeat = Arc::new((
            Mutex::new(RepeatState {
                key: None,
                stop: false,
            }),
            Condvar::new(),
        ));

        let repeat_thread = {
            let out = Arc::clone(&out);
            let repeat = Arc::clone(&repeat);
            std::thread::Builder::new()
                .name("wifihid-repeat".into())
                .spawn(move || {
                    let (lock, cv) = &*repeat;
                    let mut st = match lock.lock() {
                        Ok(g) => g,
                        Err(e) => e.into_inner(),
                    };
                    loop {
                        if st.stop {
                            break;
                        }
                        let Some(k) = &mut st.key else {
                            st = match cv.wait(st) {
                                Ok(g) => g,
                                Err(e) => e.into_inner(),
                            };
                            continue;
                        };
                        let now = Instant::now();
                        if now < k.next_at {
                            let wait = k.next_at - now;
                            st = match cv.wait_timeout(st, wait) {
                                Ok((g, _)) => g,
                                Err(e) => e.into_inner().0,
                            };
                            continue;
                        }
                        let usage = k.usage;
                        k.next_at = now + Duration::from_millis(33);
                        drop(st);
                        if let Some(code) = usage_to_evdev(usage) {
                            // value 2 = kernel-style autorepeat event.
                            let events = [(EV_KEY, code as u16, 2), (EV_SYN, SYN_REPORT, 0)];
                            let _ = emit_with(&out, &events);
                        }
                        st = match lock.lock() {
                            Ok(g) => g,
                            Err(e) => e.into_inner(),
                        };
                    }
                })
                .expect("spawn repeat pump")
        };

        let motion_thread = if smooth {
            let state = Arc::new((
                Mutex::new(MotionState {
                    pending_x: 0.0,
                    pending_y: 0.0,
                    stop: false,
                }),
                Condvar::new(),
            ));
            let pump_state = Arc::clone(&state);
            let out = Arc::clone(&out);
            let handle = std::thread::Builder::new()
                .name("wifihid-motion".into())
                .spawn(move || {
                    const TICK: Duration = Duration::from_millis(8);
                    let (lock, cv) = &*pump_state;
                    let mut m = match lock.lock() {
                        Ok(g) => g,
                        Err(e) => e.into_inner(),
                    };
                    loop {
                        while !m.stop && !m.has_step() {
                            m = match cv.wait(m) {
                                Ok(g) => g,
                                Err(e) => e.into_inner(),
                            };
                        }
                        if m.stop {
                            break;
                        }
                        let (ix, iy) = m.take_step();
                        drop(m);
                        if ix != 0 || iy != 0 {
                            let mut events = Vec::with_capacity(3);
                            if ix != 0 {
                                events.push((EV_REL, REL_X, ix));
                            }
                            if iy != 0 {
                                events.push((EV_REL, REL_Y, iy));
                            }
                            events.push((EV_SYN, SYN_REPORT, 0));
                            let _ = emit_with(&out, &events);
                        }
                        let next_tick = Instant::now() + TICK;
                        m = match lock.lock() {
                            Ok(g) => g,
                            Err(e) => e.into_inner(),
                        };
                        while !m.stop && m.has_step() {
                            let now = Instant::now();
                            if now >= next_tick {
                                break;
                            }
                            m = match cv.wait_timeout(m, next_tick - now) {
                                Ok((g, _)) => g,
                                Err(e) => e.into_inner().0,
                            };
                        }
                    }
                })
                .expect("spawn motion pump");
            Some((state, handle))
        } else {
            None
        };

        let (motion, motion_thread) = match motion_thread {
            Some((state, handle)) => (Some(state), Some(handle)),
            None => (None, None),
        };

        let unicode = Arc::new((
            Mutex::new(UnicodeState {
                backends: detect_unicode_backends(),
                warned: false,
                pending: String::new(),
                flush_at: None,
                flush_now: false,
                inflight: false,
                stop: false,
            }),
            Condvar::new(),
        ));
        let unicode_thread = {
            let out = Arc::clone(&out);
            let unicode = Arc::clone(&unicode);
            std::thread::Builder::new()
                .name("wifihid-unicode".into())
                .spawn(move || {
                    let (lock, cv) = &*unicode;
                    let mut st = match lock.lock() {
                        Ok(g) => g,
                        Err(e) => e.into_inner(),
                    };
                    loop {
                        while !st.stop && st.pending.is_empty() {
                            st = match cv.wait(st) {
                                Ok(g) => g,
                                Err(e) => e.into_inner(),
                            };
                        }
                        if st.stop {
                            break;
                        }
                        if !st.flush_now && st.pending.len() < UNICODE_MAX_SEGMENT_BYTES {
                            if let Some(deadline) = st.flush_at {
                                let now = Instant::now();
                                if now < deadline {
                                    st = match cv.wait_timeout(st, deadline - now) {
                                        Ok((g, _)) => g,
                                        Err(e) => e.into_inner().0,
                                    };
                                    continue;
                                }
                            }
                        }
                        let segment = std::mem::take(&mut st.pending);
                        st.flush_at = None;
                        st.flush_now = false;
                        st.inflight = !segment.is_empty();
                        drop(st);
                        if !segment.is_empty() {
                            type_non_ascii_segment(&out, &unicode, &segment);
                        }
                        st = match lock.lock() {
                            Ok(g) => g,
                            Err(e) => e.into_inner(),
                        };
                        st.inflight = false;
                        cv.notify_all();
                    }
                })
                .expect("spawn unicode worker")
        };

        Self {
            out,
            active_keys: Vec::new(),
            buttons: 0,
            repeat,
            motion,
            unicode,
            repeat_thread: Some(repeat_thread),
            motion_thread,
            unicode_thread: Some(unicode_thread),
            kbd_reports: 0,
            mouse_reports: 0,
        }
    }

    fn emit(&self, events: &[(u16, u16, i32)]) -> std::io::Result<()> {
        match self.out.lock() {
            Ok(mut w) => w.write_events(events),
            Err(e) => e.into_inner().write_events(events),
        }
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
        let mut events = Vec::new();
        for &usage in &self.active_keys {
            if !new_keys.contains(&usage) {
                if let Some(code) = usage_to_evdev(usage) {
                    events.push((EV_KEY, code as u16, 0));
                }
            }
        }
        for &usage in &new_keys {
            if !self.active_keys.contains(&usage) {
                if let Some(code) = usage_to_evdev(usage) {
                    events.push((EV_KEY, code as u16, 1));
                }
            }
        }
        // A buffered Unicode segment must land before any physical key change,
        // or the text can be overtaken (and land in a window focused later).
        if !events.is_empty() || !new_keys.is_empty() {
            self.wait_unicode_idle();
        }
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }

        // Track the newest held non-modifier key for typematic repeat.
        let now = Instant::now();
        {
            let (lock, cv) = &*self.repeat;
            let mut st = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            let newly = new_keys
                .iter()
                .rev()
                .find(|u| !self.active_keys.contains(u) && !is_modifier(**u))
                .copied();
            if let Some(u) = newly {
                st.key = Some(RepeatKey {
                    usage: u,
                    next_at: now + Duration::from_millis(500),
                });
                cv.notify_one();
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
                    cv.notify_one();
                }
            }
        }
        self.active_keys = new_keys;
        self.kbd_reports += 1;
    }

    /// Waits until the buffered Unicode segment has been typed, so a normal
    /// key/mouse event cannot overtake text or land in a newly focused window.
    /// Bounded by [`UNICODE_IDLE_TIMEOUT`] so a stuck helper cannot freeze input.
    fn wait_unicode_idle(&self) {
        let (lock, cv) = &*self.unicode;
        let mut st = match lock.lock() {
            Ok(g) => g,
            Err(e) => e.into_inner(),
        };
        if st.stop || (st.pending.is_empty() && !st.inflight) {
            return;
        }
        if !st.pending.is_empty() {
            st.flush_now = true;
            cv.notify_all();
        }
        let deadline = Instant::now() + UNICODE_IDLE_TIMEOUT;
        while !st.stop && (!st.pending.is_empty() || st.inflight) {
            let now = Instant::now();
            if now >= deadline {
                break;
            }
            st = match cv.wait_timeout(st, deadline - now) {
                Ok((g, _)) => g,
                Err(e) => e.into_inner().0,
            };
        }
    }

    /// Drops not-yet-typed text without waiting (used when the keyboard is
    /// disabled or the session ends, so text cannot leak into the next focus).
    pub fn cancel_text(&mut self) {
        let (lock, cv) = &*self.unicode;
        let mut st = match lock.lock() {
            Ok(g) => g,
            Err(e) => e.into_inner(),
        };
        st.pending.clear();
        st.flush_at = None;
        st.flush_now = false;
        cv.notify_all();
    }

    /// Unicode text report (KBD_REPORT marker 0x02, byte 3..2 = UTF-16LE BMP
    /// unit). A zero unit is the per-character release and needs no injection.
    ///
    /// Linux cannot emit arbitrary code points from uinput alone (the active
    /// XKB layout decides what a keycode means), so non-ASCII characters are
    /// coalesced into whole segments and dispatched on a dedicated background
    /// worker thread so subprocess/clipboard I/O never blocks heartbeats or
    /// keyboard/mouse forwarding.
    pub fn keyboard_text(&mut self, report: &[u8; 8]) {
        // Never mix a held ASCII key with a Unicode unit.
        self.release_keyboard();

        let unit = u16::from_le_bytes([report[2], report[3]]);
        if unit != 0 {
            if let Err(error) = self.type_code_unit(unit) {
                let mut st = match self.unicode.0.lock() {
                    Ok(g) => g,
                    Err(e) => e.into_inner(),
                };
                if !st.warned {
                    st.warned = true;
                    eprintln!("[pc] Unicode text input unavailable: {error}");
                }
            }
        }
        self.kbd_reports += 1;
    }

    fn type_code_unit(&mut self, unit: u16) -> Result<()> {
        let Some(ch) = char::from_u32(unit as u32) else {
            return Err(anyhow!("invalid UTF-16 code unit 0x{unit:04x}"));
        };
        if unit < 0x80 {
            self.wait_unicode_idle();
            // The firmware uses plain HID reports for ASCII, but accept a
            // marker-wrapped ASCII unit defensively.
            let Some((modifier, usage)) = char_to_usage(ch) else {
                return Err(anyhow!("no US-layout key code for {ch:?}"));
            };
            self.type_usage(modifier, usage);
            return Ok(());
        }
        self.enqueue_non_ascii(ch)
    }

    /// Presses `usage` with `modifier` and releases it, so the character lands
    /// exactly once regardless of any keys held before the report.
    fn type_usage(&mut self, modifier: u8, usage: u8) {
        let mut down = Vec::new();
        let mut modifiers = Vec::new();
        for bit in 0..8u8 {
            if modifier & (1 << bit) != 0 {
                if let Some(code) = usage_to_evdev(0xE0 + bit) {
                    modifiers.push(code as u16);
                }
            }
        }
        for &code in &modifiers {
            down.push((EV_KEY, code, 1));
        }
        if let Some(code) = usage_to_evdev(usage) {
            down.push((EV_KEY, code as u16, 1));
        }
        down.push((EV_SYN, SYN_REPORT, 0));
        let _ = self.emit(&down);
        std::thread::sleep(Duration::from_millis(4));

        let mut up = Vec::new();
        if let Some(code) = usage_to_evdev(usage) {
            up.push((EV_KEY, code as u16, 0));
        }
        for &code in modifiers.iter().rev() {
            up.push((EV_KEY, code, 0));
        }
        up.push((EV_SYN, SYN_REPORT, 0));
        let _ = self.emit(&up);
    }

    fn enqueue_non_ascii(&mut self, ch: char) -> Result<()> {
        let (lock, cv) = &*self.unicode;
        let mut st = match lock.lock() {
            Ok(g) => g,
            Err(e) => e.into_inner(),
        };
        if st.backends.is_empty() {
            return Err(anyhow!("no usable Unicode backend; {UNICODE_HINT}"));
        }
        st.pending.push(ch);
        st.flush_at = Some(Instant::now() + UNICODE_COALESCE_WINDOW);
        if st.pending.len() >= UNICODE_MAX_SEGMENT_BYTES {
            st.flush_now = true;
        }
        cv.notify_one();
        Ok(())
    }

    #[cfg(test)]
    fn paste_shortcut(&mut self) -> std::io::Result<()> {
        paste_shortcut_with(&self.out)
    }

    /// 7-byte protocol MOUSE_REPORT: buttons, dx i16, dy i16, wheel i8, hwheel i8.
    pub fn mouse(&mut self, report: &[u8; 7]) {
        let new_buttons = report[0] & 0x1F;
        let dx = i16::from_le_bytes([report[1], report[2]]) as i32;
        let dy = i16::from_le_bytes([report[3], report[4]]) as i32;
        let wheel = report[5] as i8;
        let hwheel = report[6] as i8;

        // Clicks and wheel scrolling must not overtake buffered text.
        if new_buttons != self.buttons || wheel != 0 || hwheel != 0 {
            self.wait_unicode_idle();
        }

        let mut events = Vec::new();
        for (bit, code) in MOUSE_BUTTONS {
            let was = (self.buttons & bit) != 0;
            let now = (new_buttons & bit) != 0;
            if was != now {
                events.push((EV_KEY, code, if now { 1 } else { 0 }));
            }
        }
        if dx != 0 || dy != 0 {
            if let Some(motion) = &self.motion {
                let (lock, cv) = &**motion;
                let mut m = match lock.lock() {
                    Ok(g) => g,
                    Err(e) => e.into_inner(),
                };
                let was_active = m.has_step();
                m.pending_x += dx as f32;
                m.pending_y += dy as f32;
                if !was_active && m.has_step() {
                    cv.notify_one();
                }
            } else {
                if dx != 0 {
                    events.push((EV_REL, REL_X, dx));
                }
                if dy != 0 {
                    events.push((EV_REL, REL_Y, dy));
                }
            }
        }
        if wheel != 0 {
            events.push((EV_REL, REL_WHEEL, wheel as i32));
        }
        if hwheel != 0 {
            events.push((EV_REL, REL_HWHEEL, hwheel as i32));
        }
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }
        self.buttons = new_buttons;
        self.mouse_reports += 1;
    }

    fn emit_release_keys(&mut self, events: &mut Vec<(u16, u16, i32)>) {
        for &usage in &self.active_keys {
            if let Some(code) = usage_to_evdev(usage) {
                events.push((EV_KEY, code as u16, 0));
            }
        }
        self.active_keys.clear();
    }

    fn emit_release_buttons(&mut self, events: &mut Vec<(u16, u16, i32)>) {
        for (bit, code) in MOUSE_BUTTONS {
            if (self.buttons & bit) != 0 {
                events.push((EV_KEY, code, 0));
            }
        }
        self.buttons = 0;
    }

    pub fn release_keyboard(&mut self) {
        {
            let (lock, cv) = &*self.repeat;
            let mut st = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            if st.key.take().is_some() {
                cv.notify_one();
            }
        }
        let mut events = Vec::new();
        self.emit_release_keys(&mut events);
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }
    }

    pub fn release_mouse(&mut self) {
        if let Some(motion) = &self.motion {
            let (lock, cv) = &**motion;
            let mut m = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            m.pending_x = 0.0;
            m.pending_y = 0.0;
            cv.notify_one();
        }
        let mut events = Vec::new();
        self.emit_release_buttons(&mut events);
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }
    }

    pub fn release_all(&mut self) {
        // Dropping queued text prevents it from being typed after the session
        // ended; an in-flight helper finishes and is bounded by its timeout.
        self.cancel_text();
        self.release_keyboard();
        self.release_mouse();
    }
}

impl Drop for Injector {
    fn drop(&mut self) {
        // Stop the pumps and Unicode worker first so no events land after release.
        {
            let (lock, cv) = &*self.repeat;
            let mut st = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            st.stop = true;
            cv.notify_all();
        }
        if let Some(motion) = &self.motion {
            let (lock, cv) = &**motion;
            let mut m = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            m.stop = true;
            cv.notify_all();
        }
        {
            let (lock, cv) = &*self.unicode;
            let mut st = match lock.lock() {
                Ok(g) => g,
                Err(e) => e.into_inner(),
            };
            st.stop = true;
            st.pending.clear();
            cv.notify_all();
        }
        if let Some(h) = self.repeat_thread.take() {
            let _ = h.join();
        }
        if let Some(h) = self.motion_thread.take() {
            let _ = h.join();
        }
        if let Some(h) = self.unicode_thread.take() {
            let _ = h.join();
        }
        let mut events = Vec::new();
        self.emit_release_keys(&mut events);
        self.emit_release_buttons(&mut events);
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }
        // `out` is dropped after this method returns -> UinputDevice::drop
        // destroys the virtual device (UI_DEV_DESTROY).
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Clone)]
    struct FakeWriter(Arc<Mutex<Vec<(u16, u16, i32)>>>);

    impl EventWriter for FakeWriter {
        fn write_events(&mut self, events: &[(u16, u16, i32)]) -> std::io::Result<()> {
            self.0.lock().unwrap().extend_from_slice(events);
            Ok(())
        }
    }

    fn fake(smooth: bool) -> (Injector, Arc<Mutex<Vec<(u16, u16, i32)>>>) {
        let log = Arc::new(Mutex::new(Vec::new()));
        let inj = Injector::with_writer(Box::new(FakeWriter(Arc::clone(&log))), smooth);
        (inj, log)
    }

    #[test]
    fn hid_usage_to_evdev_table() {
        assert_eq!(usage_to_evdev(0x04), Some(30)); // A -> KEY_A
        assert_eq!(usage_to_evdev(0x1D), Some(44)); // Z -> KEY_Z
        assert_eq!(usage_to_evdev(0x28), Some(28)); // Enter
        assert_eq!(usage_to_evdev(0x2A), Some(14)); // Backspace
        assert_eq!(usage_to_evdev(0x2C), Some(57)); // Space
        assert_eq!(usage_to_evdev(0x4F), Some(106)); // Right arrow
        assert_eq!(usage_to_evdev(0x52), Some(103)); // Up arrow
        assert_eq!(usage_to_evdev(0x29), Some(1)); // Esc
        assert_eq!(usage_to_evdev(0xE0), Some(29)); // LeftCtrl
        assert_eq!(usage_to_evdev(0xE1), Some(42)); // LeftShift
        assert_eq!(usage_to_evdev(0xE2), Some(56)); // LeftAlt
        assert_eq!(usage_to_evdev(0xE3), Some(125)); // LeftMeta
        assert_eq!(usage_to_evdev(0xE5), Some(54)); // RightShift
        assert_eq!(usage_to_evdev(0xE7), Some(126)); // RightMeta
        assert_eq!(usage_to_evdev(0x00), None);
        assert_eq!(usage_to_evdev(0x66), None);
        // ISO-only "Non-US # and ~" has no evdev counterpart in the US table
        // and falls back to KEY_BACKSLASH.
        assert_eq!(usage_to_evdev(0x32), Some(43));
        // Every usage in the 0x04..=0x65 range that the descriptor can send
        // resolves to an evdev code, and all codes are unique except that
        // deliberate 0x31/0x32 alias.
        let mut seen = std::collections::HashSet::new();
        for usage in 0x04u8..=0x65 {
            let code = usage_to_evdev(usage).unwrap_or_else(|| panic!("usage 0x{usage:02x}"));
            if usage != 0x32 {
                assert!(
                    seen.insert(code),
                    "duplicate evdev code {code} for usage 0x{usage:02x}"
                );
            }
        }
        assert!(seen.contains(&43));
    }

    #[test]
    fn keyboard_report_emits_diff_events_with_sync() {
        let (mut inj, log) = fake(false);
        let mut report = [0u8; 8];
        report[0] = 0x02; // LeftShift
        report[2] = 0x04; // 'a'
        inj.keyboard(&report);
        {
            let g = log.lock().unwrap();
            assert_eq!(
                *g,
                vec![(EV_KEY, 42, 1), (EV_KEY, 30, 1), (EV_SYN, SYN_REPORT, 0)],
                "shift+a press"
            );
        }
        // Same report again: no key diff events (repeat pump handles repeats).
        log.lock().unwrap().clear();
        inj.keyboard(&report);
        assert!(log.lock().unwrap().is_empty());

        // Release 'a' while keeping Shift, then release Shift.
        report[2] = 0;
        inj.keyboard(&report);
        assert_eq!(
            *log.lock().unwrap(),
            vec![(EV_KEY, 30, 0), (EV_SYN, SYN_REPORT, 0)]
        );
        log.lock().unwrap().clear();
        report[0] = 0;
        inj.keyboard(&report);
        assert_eq!(
            *log.lock().unwrap(),
            vec![(EV_KEY, 42, 0), (EV_SYN, SYN_REPORT, 0)]
        );
        assert_eq!(inj.kbd_reports, 4);
    }

    #[test]
    fn mouse_report_emits_buttons_motion_and_wheel() {
        let (mut inj, log) = fake(false);
        // Left button down, dx=5, dy=-3, wheel=+1.
        let report: [u8; 7] = [
            0x01,
            5,
            0,
            (-3i16).to_le_bytes()[0],
            (-3i16).to_le_bytes()[1],
            1,
            0,
        ];
        inj.mouse(&report);
        assert_eq!(
            *log.lock().unwrap(),
            vec![
                (EV_KEY, BTN_LEFT, 1),
                (EV_REL, REL_X, 5),
                (EV_REL, REL_Y, -3),
                (EV_REL, REL_WHEEL, 1),
                (EV_SYN, SYN_REPORT, 0),
            ]
        );
        log.lock().unwrap().clear();
        // Release button, no motion, horizontal wheel -1.
        inj.mouse(&[0x00, 0, 0, 0, 0, 0, 0xFF]);
        assert_eq!(
            *log.lock().unwrap(),
            vec![
                (EV_KEY, BTN_LEFT, 0),
                (EV_REL, REL_HWHEEL, -1),
                (EV_SYN, SYN_REPORT, 0)
            ]
        );

        // Side buttons map to BTN_SIDE / BTN_EXTRA.
        log.lock().unwrap().clear();
        let mut rep = [0u8; 7];
        rep[0] = 0x18;
        inj.mouse(&rep);
        assert_eq!(
            *log.lock().unwrap(),
            vec![
                (EV_KEY, BTN_SIDE, 1),
                (EV_KEY, BTN_EXTRA, 1),
                (EV_SYN, SYN_REPORT, 0)
            ]
        );
    }

    #[test]
    fn typematic_repeat_fires_after_delay_and_stops_on_release() {
        let (mut inj, log) = fake(false);
        // Backspace pressed (usage 0x2A -> KEY_BACKSPACE 14).
        inj.keyboard(&[0, 0, 0x2A, 0, 0, 0, 0, 0]);
        log.lock().unwrap().clear();
        std::thread::sleep(Duration::from_millis(650));
        let repeats = log
            .lock()
            .unwrap()
            .iter()
            .filter(|e| **e == (EV_KEY, 14, 2))
            .count();
        // 500 ms initial delay + 33 ms period -> ~5 repeats within 650 ms.
        assert!(
            (2..=8).contains(&repeats),
            "expected ~4-5 repeats, got {repeats}"
        );
        // Releasing the key stops the repeat pump.
        inj.keyboard(&[0u8; 8]);
        std::thread::sleep(Duration::from_millis(60));
        log.lock().unwrap().clear();
        std::thread::sleep(Duration::from_millis(160));
        assert!(
            !log.lock().unwrap().iter().any(|e| *e == (EV_KEY, 14, 2)),
            "repeat events continued after key release"
        );
        assert_eq!(inj.kbd_reports, 2);
    }

    #[test]
    fn unicode_backend_order_prefers_native_tools() {
        let all = |_: &str| true;
        // Wayland: wtype first, clipboards next, xdotool last (XWayland only).
        assert_eq!(
            unicode_backend_order(true, true, &all),
            vec![
                UnicodeBackend::Wtype,
                UnicodeBackend::WlCopy,
                UnicodeBackend::Xclip,
                UnicodeBackend::Xsel,
                UnicodeBackend::Xdotool,
            ]
        );
        // Wayland without DISPLAY never sees X tools.
        let wayland_only = |name: &str| matches!(name, "wtype" | "wl-copy");
        assert_eq!(
            unicode_backend_order(true, false, &wayland_only),
            vec![UnicodeBackend::Wtype, UnicodeBackend::WlCopy]
        );
        // X11: xdotool first, then clipboard tools.
        assert_eq!(
            unicode_backend_order(false, true, &all),
            vec![
                UnicodeBackend::Xdotool,
                UnicodeBackend::Xclip,
                UnicodeBackend::Xsel,
            ]
        );
        assert!(unicode_backend_order(false, false, &all).is_empty());
        let none = |_: &str| false;
        assert!(unicode_backend_order(true, true, &none).is_empty());
    }

    #[test]
    fn unicode_helper_arguments_survive_tool_parsers() {
        // wtype rejects a zero delay ("Invalid sleep time"), so keep >= 1 ms.
        assert_eq!(
            unicode_helper_args(UnicodeBackend::Wtype),
            Some(&["-d", "1", "--"][..])
        );
        assert_eq!(
            unicode_helper_args(UnicodeBackend::Xdotool),
            Some(&["type", "--clearmodifiers", "--delay", "0", "--"][..])
        );
        assert_eq!(unicode_helper_args(UnicodeBackend::WlCopy), None);
        assert_eq!(unicode_helper_args(UnicodeBackend::Xclip), None);
        assert_eq!(unicode_helper_args(UnicodeBackend::Xsel), None);
        assert!(
            !unicode_helper_args(UnicodeBackend::Wtype)
                .unwrap()
                .windows(2)
                .any(|w| w == ["-d", "0"]),
            "wtype must never be given a zero sleep time"
        );
    }

    #[test]
    fn text_marker_types_shifted_ascii_unit_once() {
        let (mut inj, log) = fake(false);
        let mut report = [0u8; 8];
        report[1] = 0x02; // Unicode text marker (receiver clears byte 1)
        report[2] = b'A' as u8;
        report[3] = 0;
        inj.keyboard_text(&report);
        assert_eq!(
            *log.lock().unwrap(),
            vec![
                (EV_KEY, 42, 1), // LeftShift
                (EV_KEY, 30, 1), // KEY_A
                (EV_SYN, SYN_REPORT, 0),
                (EV_KEY, 30, 0),
                (EV_KEY, 42, 0),
                (EV_SYN, SYN_REPORT, 0),
            ]
        );
        assert_eq!(inj.kbd_reports, 1);
        assert!(inj.active_keys.is_empty());
    }

    #[test]
    fn text_marker_release_unit_does_not_inject() {
        let (mut inj, log) = fake(false);
        inj.keyboard_text(&[0, 0, 0, 0, 0, 0, 0, 0]);
        assert!(log.lock().unwrap().is_empty());
        assert_eq!(inj.kbd_reports, 1);
    }

    #[test]
    fn clipboard_fallback_pastes_with_ctrl_v() {
        let (mut inj, log) = fake(false);
        inj.paste_shortcut().unwrap();
        assert_eq!(
            *log.lock().unwrap(),
            vec![
                (EV_KEY, KEY_LEFTCTRL, 1),
                (EV_KEY, KEY_V, 1),
                (EV_SYN, SYN_REPORT, 0),
                (EV_KEY, KEY_V, 0),
                (EV_KEY, KEY_LEFTCTRL, 0),
                (EV_SYN, SYN_REPORT, 0),
            ]
        );
    }

    #[test]
    fn unicode_without_a_backend_is_counted_not_replayed() {
        let (mut inj, log) = fake(false);
        inj.unicode.0.lock().unwrap().backends.clear();
        let mut report = [0u8; 8];
        report[2] = 0x2D; // U+4E2D 中
        report[3] = 0x4E;
        inj.keyboard_text(&report);
        assert!(log.lock().unwrap().is_empty());
        assert_eq!(inj.kbd_reports, 1);
        assert!(inj.unicode.0.lock().unwrap().warned);
    }

    #[test]
    fn helper_program_gets_the_utf8_character() {
        use std::os::unix::fs::PermissionsExt;

        let dir = std::env::temp_dir().join(format!("wifihid-unicode-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let out = dir.join("typed.txt");
        let script = dir.join("fake-typer");
        std::fs::write(&script, "#!/bin/sh\nprintf '%s' \"$2\" > \"$1\"\n").unwrap();
        let mut perms = std::fs::metadata(&script).unwrap().permissions();
        perms.set_mode(0o755);
        std::fs::set_permissions(&script, perms).unwrap();

        let ok = run_program(script.to_str().unwrap(), &[out.to_str().unwrap()], "中").unwrap();
        assert!(ok, "fake helper should exit 0");
        assert_eq!(std::fs::read_to_string(&out).unwrap(), "中");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn unicode_idle_wait_blocks_until_text_is_done() {
        let (inj, _log) = fake(false);
        {
            let mut st = inj.unicode.0.lock().unwrap();
            st.pending.clear();
            st.inflight = true;
        }
        let unicode = Arc::clone(&inj.unicode);
        let worker = std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(80));
            let (lock, cv) = &*unicode;
            let mut st = lock.lock().unwrap();
            st.inflight = false;
            cv.notify_all();
        });
        let started = Instant::now();
        inj.wait_unicode_idle();
        assert!(
            started.elapsed() >= Duration::from_millis(40),
            "waited only {:?} for in-flight text",
            started.elapsed()
        );
        worker.join().unwrap();
        assert!(!inj.unicode.0.lock().unwrap().inflight);
    }

    #[test]
    fn hung_helpers_are_killed_instead_of_blocking_teardown() {
        use std::os::unix::fs::PermissionsExt;

        let dir =
            std::env::temp_dir().join(format!("wifihid-helper-timeout-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let script = dir.join("hung-helper");
        std::fs::write(&script, "#!/bin/sh\nexec sleep 5\n").unwrap();
        let mut perms = std::fs::metadata(&script).unwrap().permissions();
        perms.set_mode(0o755);
        std::fs::set_permissions(&script, perms).unwrap();

        let child = Command::new(&script)
            .stdin(std::process::Stdio::null())
            .spawn()
            .unwrap();
        let started = Instant::now();
        let result = wait_child_with_timeout(child, Duration::from_millis(60));
        assert!(result.is_err(), "hung helper must time out");
        assert!(started.elapsed() < Duration::from_secs(2));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn releases_are_emitted_on_release_and_drop() {
        let log = Arc::new(Mutex::new(Vec::new()));
        {
            let mut inj = Injector::with_writer(Box::new(FakeWriter(Arc::clone(&log))), false);
            inj.keyboard(&[0, 0, 0x2A, 0, 0, 0, 0, 0]); // Backspace
            inj.mouse(&[0x01, 0, 0, 0, 0, 0, 0]);
            log.lock().unwrap().clear();
            // Dropping without an explicit release must still release keys and
            // buttons.
        }
        let g = log.lock().unwrap();
        assert!(
            g.contains(&(EV_KEY, 14, 0)),
            "Backspace release on drop: {g:?}"
        );
        assert!(
            g.contains(&(EV_KEY, BTN_LEFT, 0)),
            "button release on drop: {g:?}"
        );
        assert_eq!(g.last(), Some(&(EV_SYN, SYN_REPORT, 0)));
    }
}
