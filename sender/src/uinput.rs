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
//!     smoothed through a 125 Hz pump (8 ms tick, 55% of the pending delta);
//!   * dropping the injector releases everything, stops the pumps and destroys
//!     the uinput device.

use std::fs::{File, OpenOptions};
use std::io::Write;
use std::os::fd::AsRawFd;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use anyhow::{anyhow, Result};

use crate::keymap::usage_to_evdev;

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
}

struct MotionState {
    pending_x: f32,
    pending_y: f32,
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

pub struct Injector {
    out: Arc<Mutex<Box<dyn EventWriter + Send>>>,
    active_keys: Vec<u8>,
    buttons: u8,
    repeat: Arc<Mutex<RepeatState>>,
    motion: Option<Arc<Mutex<MotionState>>>,
    stop: Arc<AtomicBool>,
    repeat_thread: Option<JoinHandle<()>>,
    motion_thread: Option<JoinHandle<()>>,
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
        let stop = Arc::new(AtomicBool::new(false));
        let repeat = Arc::new(Mutex::new(RepeatState { key: None }));

        let repeat_thread = {
            let out = Arc::clone(&out);
            let repeat = Arc::clone(&repeat);
            let stop = Arc::clone(&stop);
            std::thread::Builder::new()
                .name("wifihid-repeat".into())
                .spawn(move || loop {
                    std::thread::sleep(Duration::from_millis(8));
                    if stop.load(Ordering::Relaxed) {
                        break;
                    }
                    let fire = {
                        let mut st = match repeat.lock() {
                            Ok(g) => g,
                            Err(e) => e.into_inner(),
                        };
                        if let Some(k) = &mut st.key {
                            let now = Instant::now();
                            if now >= k.next_at {
                                k.next_at = now + Duration::from_millis(33);
                                Some(k.usage)
                            } else {
                                None
                            }
                        } else {
                            None
                        }
                    };
                    if let Some(usage) = fire {
                        if let Some(code) = usage_to_evdev(usage) {
                            // value 2 = kernel-style autorepeat event.
                            let events = [(EV_KEY, code as u16, 2), (EV_SYN, SYN_REPORT, 0)];
                            if let Ok(mut w) = out.lock() {
                                let _ = w.write_events(&events);
                            }
                        }
                    }
                })
                .expect("spawn repeat pump")
        };

        let motion_thread = if smooth {
            let state = Arc::new(Mutex::new(MotionState {
                pending_x: 0.0,
                pending_y: 0.0,
            }));
            let pump_state = Arc::clone(&state);
            let out = Arc::clone(&out);
            let stop = Arc::clone(&stop);
            let handle = std::thread::Builder::new()
                .name("wifihid-motion".into())
                .spawn(move || loop {
                    std::thread::sleep(Duration::from_millis(8));
                    if stop.load(Ordering::Relaxed) {
                        break;
                    }
                    let (ix, iy) = {
                        let mut m = match pump_state.lock() {
                            Ok(g) => g,
                            Err(e) => e.into_inner(),
                        };
                        let ix = (m.pending_x * 0.55).round() as i32;
                        let iy = (m.pending_y * 0.55).round() as i32;
                        m.pending_x -= ix as f32;
                        m.pending_y -= iy as f32;
                        (ix, iy)
                    };
                    if ix != 0 || iy != 0 {
                        let mut events = Vec::with_capacity(3);
                        if ix != 0 {
                            events.push((EV_REL, REL_X, ix));
                        }
                        if iy != 0 {
                            events.push((EV_REL, REL_Y, iy));
                        }
                        events.push((EV_SYN, SYN_REPORT, 0));
                        if let Ok(mut w) = out.lock() {
                            let _ = w.write_events(&events);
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

        Self {
            out,
            active_keys: Vec::new(),
            buttons: 0,
            repeat,
            motion,
            stop,
            repeat_thread: Some(repeat_thread),
            motion_thread,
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
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }

        // Track the newest held non-modifier key for typematic repeat.
        let now = Instant::now();
        if let Ok(mut st) = self.repeat.lock() {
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
                }
            }
        }
        self.active_keys = new_keys;
        self.kbd_reports += 1;
    }

    /// 7-byte protocol MOUSE_REPORT: buttons, dx i16, dy i16, wheel i8, hwheel i8.
    pub fn mouse(&mut self, report: &[u8; 7]) {
        let new_buttons = report[0] & 0x1F;
        let dx = i16::from_le_bytes([report[1], report[2]]) as i32;
        let dy = i16::from_le_bytes([report[3], report[4]]) as i32;
        let wheel = report[5] as i8;
        let hwheel = report[6] as i8;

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
                if let Ok(mut m) = motion.lock() {
                    m.pending_x += dx as f32;
                    m.pending_y += dy as f32;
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
        if let Ok(mut st) = self.repeat.lock() {
            st.key = None;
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
            if let Ok(mut m) = motion.lock() {
                m.pending_x = 0.0;
                m.pending_y = 0.0;
            }
        }
        let mut events = Vec::new();
        self.emit_release_buttons(&mut events);
        if !events.is_empty() {
            events.push((EV_SYN, SYN_REPORT, 0));
            let _ = self.emit(&events);
        }
    }

    pub fn release_all(&mut self) {
        self.release_keyboard();
        self.release_mouse();
    }
}

impl Drop for Injector {
    fn drop(&mut self) {
        // Stop the pumps first so no repeated key/motion lands after release.
        self.stop.store(true, Ordering::Relaxed);
        if let Some(h) = self.repeat_thread.take() {
            let _ = h.join();
        }
        if let Some(h) = self.motion_thread.take() {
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
