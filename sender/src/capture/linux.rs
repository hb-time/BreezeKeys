//! Linux evdev capture (/dev/input/event*).
//!
//! Reads keyboard and mouse event devices with poll() without grabbing them,
//! so the local desktop keeps working. Requires read access to the event
//! nodes: root or membership in the "input" group.
//!
//! This backend mirrors the Windows one (same InputEvent stream) and is kept
//! intentionally small; it is compile-checked for Linux targets but is not
//! exercised by the Windows test run of Phase 4.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

use anyhow::{bail, Result};
use tokio::sync::mpsc::UnboundedSender;

use super::{CaptureOptions, CaptureSession, InputEvent};
use crate::hid::{BTN_BACK, BTN_FORWARD, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT};
use crate::keymap::evdev_to_action;

const EV_KEY: u16 = 0x01;
const EV_REL: u16 = 0x02;
const REL_X: u16 = 0x00;
const REL_Y: u16 = 0x01;
const REL_HWHEEL: u16 = 0x06;
const REL_WHEEL: u16 = 0x08;

const BTN_LEFT_CODE: u16 = 0x110;
const BTN_RIGHT_CODE: u16 = 0x111;
const BTN_MIDDLE_CODE: u16 = 0x112;
const BTN_SIDE_CODE: u16 = 0x113;
const BTN_EXTRA_CODE: u16 = 0x114;

/// _IOC(_IOC_READ, 'E', 0x20 + ev, len) for EVIOCGBIT.
const fn eviocgbit(ev: u32, len: usize) -> libc::c_ulong {
    ((2u32 << 30) | ((len as u32) << 16) | ((b'E' as u32) << 8) | (0x20 + ev)) as libc::c_ulong
}

struct Device {
    fd: libc::c_int,
    keyboard: bool,
    mouse: bool,
}

fn open_devices() -> Vec<Device> {
    let mut found = Vec::new();
    for idx in 0..32 {
        let path = format!("/dev/input/event{idx}\0");
        let fd = unsafe {
            libc::open(
                path.as_ptr() as *const libc::c_char,
                libc::O_RDONLY | libc::O_NONBLOCK | libc::O_CLOEXEC,
            )
        };
        if fd < 0 {
            continue;
        }
        let mut ev_bits = [0u8; 8];
        let ok = unsafe { libc::ioctl(fd, eviocgbit(0, ev_bits.len()), ev_bits.as_mut_ptr()) } >= 0;
        let has_key = ok && (ev_bits[EV_KEY as usize / 8] & (1 << (EV_KEY % 8))) != 0;
        let has_rel = ok && (ev_bits[EV_REL as usize / 8] & (1 << (EV_REL % 8))) != 0;
        let mut rel_bits = [0u8; 8];
        let rel_ok = has_rel
            && unsafe {
                libc::ioctl(
                    fd,
                    eviocgbit(EV_REL as u32, rel_bits.len()),
                    rel_bits.as_mut_ptr(),
                )
            } >= 0;
        let has_rel_x = rel_ok && (rel_bits[REL_X as usize / 8] & (1 << (REL_X % 8))) != 0;
        let mouse = has_rel && has_rel_x;
        // Mice also report EV_KEY (BTN_* codes); only devices without relative
        // axes are classified as keyboards.
        let keyboard = has_key && !has_rel_x;
        if mouse || keyboard {
            found.push(Device {
                fd,
                keyboard,
                mouse,
            });
        } else {
            unsafe { libc::close(fd) };
        }
    }
    found
}

fn run_capture(
    opts: &CaptureOptions,
    tx: UnboundedSender<InputEvent>,
    ready: &std::sync::mpsc::Sender<Result<(), String>>,
    stop: Arc<AtomicBool>,
) -> Result<()> {
    let devices: Vec<Device> = open_devices()
        .into_iter()
        .filter(|d| (d.keyboard && opts.keyboard) || (d.mouse && opts.mouse))
        .collect();
    if devices.is_empty() {
        let msg = "no readable keyboard/mouse event devices under /dev/input \
                   (run as root or add the user to the 'input' group)"
            .to_string();
        let _ = ready.send(Err(msg.clone()));
        bail!(msg);
    }

    let mut pfds: Vec<libc::pollfd> = devices
        .iter()
        .map(|d| libc::pollfd {
            fd: d.fd,
            events: libc::POLLIN,
            revents: 0,
        })
        .collect();
    let _ = ready.send(Ok(()));

    let mut buttons = 0u8;
    while !stop.load(Ordering::Relaxed) {
        let rc = unsafe { libc::poll(pfds.as_mut_ptr(), pfds.len() as libc::nfds_t, 200) };
        if rc <= 0 {
            continue;
        }
        for (i, pfd) in pfds.iter_mut().enumerate() {
            if pfd.revents & libc::POLLIN == 0 {
                continue;
            }
            let dev = &devices[i];
            loop {
                let mut ev: libc::input_event = unsafe { std::mem::zeroed() };
                let n = unsafe {
                    libc::read(
                        dev.fd,
                        &mut ev as *mut libc::input_event as *mut libc::c_void,
                        std::mem::size_of::<libc::input_event>(),
                    )
                };
                if n <= 0 || n as usize != std::mem::size_of::<libc::input_event>() {
                    break;
                }
                match ev.type_ {
                    EV_KEY => {
                        let code = ev.code;
                        if (BTN_LEFT_CODE..=0x117).contains(&code) {
                            if !dev.mouse || ev.value == 2 {
                                continue;
                            }
                            let bit = match code {
                                BTN_LEFT_CODE => BTN_LEFT,
                                BTN_RIGHT_CODE => BTN_RIGHT,
                                BTN_MIDDLE_CODE => BTN_MIDDLE,
                                BTN_SIDE_CODE => BTN_BACK,
                                BTN_EXTRA_CODE => BTN_FORWARD,
                                _ => continue,
                            };
                            if ev.value != 0 {
                                buttons |= bit;
                            } else {
                                buttons &= !bit;
                            }
                            let _ = tx.send(InputEvent::MouseButtons { mask: buttons });
                        } else if dev.keyboard && ev.value != 2 {
                            if let Some(action) = evdev_to_action(code as u32) {
                                let _ = tx.send(InputEvent::Key {
                                    action,
                                    down: ev.value != 0,
                                });
                            }
                        }
                    }
                    EV_REL if dev.mouse => {
                        let value = ev.value;
                        if value == 0 {
                            continue;
                        }
                        match ev.code {
                            REL_X => {
                                let _ = tx.send(InputEvent::MouseMove { dx: value, dy: 0 });
                            }
                            REL_Y => {
                                let _ = tx.send(InputEvent::MouseMove { dx: 0, dy: value });
                            }
                            REL_WHEEL => {
                                let _ = tx.send(InputEvent::MouseWheel {
                                    wheel: value,
                                    hwheel: 0,
                                });
                            }
                            REL_HWHEEL => {
                                let _ = tx.send(InputEvent::MouseWheel {
                                    wheel: 0,
                                    hwheel: value,
                                });
                            }
                            _ => {}
                        }
                    }
                    _ => {}
                }
            }
        }
    }
    for dev in &devices {
        unsafe { libc::close(dev.fd) };
    }
    Ok(())
}

pub fn spawn(
    opts: CaptureOptions,
) -> Result<(
    CaptureSession,
    tokio::sync::mpsc::UnboundedReceiver<InputEvent>,
)> {
    let (tx, rx) = tokio::sync::mpsc::unbounded_channel::<InputEvent>();
    let (ready_tx, ready_rx) = std::sync::mpsc::channel::<Result<(), String>>();
    let stop = Arc::new(AtomicBool::new(false));
    let stop_thread = stop.clone();
    let tx_thread = tx.clone();
    let thread = std::thread::Builder::new()
        .name("wifihid-capture".to_string())
        .spawn(move || {
            let result = run_capture(&opts, tx_thread.clone(), &ready_tx, stop_thread);
            let _ = tx_thread.send(InputEvent::CaptureStopped(
                result.err().map(|e| e.to_string()),
            ));
        })?;
    match ready_rx.recv_timeout(Duration::from_secs(3)) {
        Ok(Ok(())) => {}
        Ok(Err(e)) => {
            let _ = thread.join();
            bail!("capture setup failed: {e}");
        }
        Err(_) => bail!("capture thread did not become ready in time"),
    }
    let stop_fn: Box<dyn Fn() + Send + Sync> =
        Box::new(move || stop.store(true, Ordering::Relaxed));
    Ok((
        CaptureSession {
            join: Some(thread),
            stop: stop_fn,
        },
        rx,
    ))
}
