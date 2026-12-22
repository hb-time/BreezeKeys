//! Windows system-wide capture.
//!
//! Keyboard: WH_KEYBOARD_LL hook (KBDLLHOOKSTRUCT -> VK/scan code -> HID usage).
//!   Synthetic events (LLKHF_INJECTED) are ignored unless `allow_injected`.
//! Mouse: Raw Input (WM_INPUT on a message-only window registered with
//!   RIDEV_INPUTSINK). Raw input gives true relative deltas (lLastX/lLastY),
//!   so fast flicks and multi-monitor / screen-edge situations do not clamp
//!   the movement the way cursor-position deltas would.

use std::cell::RefCell;
use std::ffi::c_void;
use std::mem::size_of;
use std::ptr;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{mpsc as std_mpsc, OnceLock};
use std::time::Duration;

use anyhow::{anyhow, bail, Result};
use tokio::sync::mpsc::UnboundedSender;
use windows_sys::Win32::Foundation::{GetLastError, HINSTANCE, HWND, LPARAM, LRESULT, WPARAM};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::Threading::GetCurrentThreadId;
use windows_sys::Win32::UI::Input::{
    GetRawInputData, RegisterRawInputDevices, HRAWINPUT, RAWINPUT, RAWINPUTDEVICE, RAWINPUTHEADER,
    RAWMOUSE,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CallNextHookEx, CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW, GetMessageW,
    PostThreadMessageW, RegisterClassExW, SetWindowsHookExW, TranslateMessage, UnhookWindowsHookEx,
    UnregisterClassW, HC_ACTION, HHOOK, HWND_MESSAGE, KBDLLHOOKSTRUCT, LLKHF_EXTENDED,
    LLKHF_INJECTED, MSG, WH_KEYBOARD_LL, WM_INPUT, WM_KEYDOWN, WM_KEYUP, WM_QUIT, WM_SYSKEYDOWN,
    WM_SYSKEYUP, WNDCLASSEXW,
};

use super::{CaptureOptions, CaptureSession, InputEvent};
use crate::hid::{BTN_BACK, BTN_FORWARD, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT};
use crate::keymap::vk_scan_to_action;

// Stable Win32 constant values (kept local so the build does not depend on
// which windows-sys feature happens to re-export them).
const RIDEV_INPUTSINK: u32 = 0x0000_0100;
const RIDEV_REMOVE: u32 = 0x0000_0001;
const RID_INPUT: u32 = 0x1000_0003;
const RIM_TYPEMOUSE: u32 = 0;
const MOUSE_MOVE_ABSOLUTE: u16 = 0x0001;
const RI_MOUSE_LEFT_BUTTON_DOWN: u16 = 0x0001;
const RI_MOUSE_LEFT_BUTTON_UP: u16 = 0x0002;
const RI_MOUSE_RIGHT_BUTTON_DOWN: u16 = 0x0004;
const RI_MOUSE_RIGHT_BUTTON_UP: u16 = 0x0008;
const RI_MOUSE_MIDDLE_BUTTON_DOWN: u16 = 0x0010;
const RI_MOUSE_MIDDLE_BUTTON_UP: u16 = 0x0020;
const RI_MOUSE_BUTTON_4_DOWN: u16 = 0x0040;
const RI_MOUSE_BUTTON_4_UP: u16 = 0x0080;
const RI_MOUSE_BUTTON_5_DOWN: u16 = 0x0100;
const RI_MOUSE_BUTTON_5_UP: u16 = 0x0200;
const RI_MOUSE_WHEEL: u16 = 0x0400;
const RI_MOUSE_HWHEEL: u16 = 0x0800;
const WHEEL_DELTA: i32 = 120;
const ERROR_CLASS_ALREADY_EXISTS: u32 = 1410;

static EVENT_TX: OnceLock<UnboundedSender<InputEvent>> = OnceLock::new();
static ALLOW_INJECTED: AtomicBool = AtomicBool::new(false);
static CAPTURE_THREAD_ID: AtomicU32 = AtomicU32::new(0);

#[derive(Default, Clone, Copy)]
struct MouseButtons {
    mask: u8,
    wheel_acc: i32,
    hwheel_acc: i32,
}

thread_local! {
    static MOUSE_STATE: RefCell<MouseButtons> = RefCell::new(MouseButtons::default());
}

fn send_event(ev: InputEvent) {
    if let Some(tx) = EVENT_TX.get() {
        let _ = tx.send(ev);
    }
}

unsafe extern "system" fn keyboard_hook(code: i32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    if code == HC_ACTION as i32 && lparam != 0 {
        let kb = &*(lparam as *const KBDLLHOOKSTRUCT);
        let injected = (kb.flags & LLKHF_INJECTED) != 0;
        if ALLOW_INJECTED.load(Ordering::Relaxed) || !injected {
            let msg = wparam as u32;
            let down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            let up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
            if down || up {
                let extended = (kb.flags & LLKHF_EXTENDED) != 0;
                if let Some(action) =
                    vk_scan_to_action(kb.vkCode as u16, kb.scanCode as u8, extended)
                {
                    send_event(InputEvent::Key { action, down });
                }
            }
        }
    }
    CallNextHookEx(ptr::null_mut(), code, wparam, lparam)
}

#[repr(align(8))]
struct AlignedRawInput([u8; 256]);

unsafe fn process_raw_mouse(raw: &RAWMOUSE) {
    let us_flags = raw.usFlags;
    let inner = raw.Anonymous.Anonymous;
    let button_flags = inner.usButtonFlags;
    let button_data = inner.usButtonData;

    // Relative motion only. Absolute devices (tablets, RDP sessions) report
    // coordinates instead of deltas and are not forwarded.
    if (us_flags & MOUSE_MOVE_ABSOLUTE) == 0 {
        let dx = raw.lLastX;
        let dy = raw.lLastY;
        if dx != 0 || dy != 0 {
            send_event(InputEvent::MouseMove { dx, dy });
        }
    }

    let mut button_changed = false;
    let mut mask = 0u8;
    MOUSE_STATE.with(|cell| {
        let mut st = cell.borrow_mut();
        let transitions: [(u16, u16, u8); 5] = [
            (RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, BTN_LEFT),
            (
                RI_MOUSE_RIGHT_BUTTON_DOWN,
                RI_MOUSE_RIGHT_BUTTON_UP,
                BTN_RIGHT,
            ),
            (
                RI_MOUSE_MIDDLE_BUTTON_DOWN,
                RI_MOUSE_MIDDLE_BUTTON_UP,
                BTN_MIDDLE,
            ),
            (RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, BTN_BACK),
            (RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, BTN_FORWARD),
        ];
        for (down_flag, up_flag, bit) in transitions {
            if button_flags & down_flag != 0 {
                // A synthetic UP+DOWN pair can arrive in the same packet
                // (e.g. a very fast click merged by the OS): apply UP first
                // below only if the DOWN bit is absent, so DOWN wins here.
                st.mask |= bit;
                button_changed = true;
            } else if button_flags & up_flag != 0 {
                st.mask &= !bit;
                button_changed = true;
            }
        }
        // Wheel: usButtonData is a signed delta in units of 120 per detent.
        // Remainders are accumulated so slow touchpad scrolling is not lost.
        if button_flags & RI_MOUSE_WHEEL != 0 {
            st.wheel_acc += button_data as i16 as i32;
            let clicks = st.wheel_acc / WHEEL_DELTA;
            st.wheel_acc %= WHEEL_DELTA;
            if clicks != 0 {
                send_event(InputEvent::MouseWheel {
                    wheel: clicks,
                    hwheel: 0,
                });
            }
        }
        if button_flags & RI_MOUSE_HWHEEL != 0 {
            st.hwheel_acc += button_data as i16 as i32;
            let clicks = st.hwheel_acc / WHEEL_DELTA;
            st.hwheel_acc %= WHEEL_DELTA;
            if clicks != 0 {
                send_event(InputEvent::MouseWheel {
                    wheel: 0,
                    hwheel: clicks,
                });
            }
        }
        mask = st.mask;
    });
    if button_changed {
        send_event(InputEvent::MouseButtons { mask });
    }
}

unsafe fn handle_wm_input(lparam: LPARAM) {
    let hraw = lparam as HRAWINPUT;
    let header_size = size_of::<RAWINPUTHEADER>() as u32;
    let mut size: u32 = 0;
    let first = GetRawInputData(hraw, RID_INPUT, ptr::null_mut(), &mut size, header_size);
    if first == u32::MAX || size == 0 || size as usize > 256 {
        return;
    }
    let mut buffer = AlignedRawInput([0u8; 256]);
    let mut filled = size;
    let copied = GetRawInputData(
        hraw,
        RID_INPUT,
        buffer.0.as_mut_ptr() as *mut c_void,
        &mut filled,
        header_size,
    );
    if copied == u32::MAX || copied == 0 {
        return;
    }
    let raw = &*(buffer.0.as_ptr() as *const RAWINPUT);
    if raw.header.dwType == RIM_TYPEMOUSE {
        let mouse = raw.data.mouse;
        process_raw_mouse(&mouse);
    }
}

unsafe extern "system" fn wnd_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    if msg == WM_INPUT {
        handle_wm_input(lparam);
        return 0; // handled (DefWindowProc must not see WM_INPUT)
    }
    DefWindowProcW(hwnd, msg, wparam, lparam)
}

unsafe fn run_capture(
    opts: &CaptureOptions,
    ready: &std_mpsc::Sender<Result<(), String>>,
) -> Result<()> {
    let hinstance: HINSTANCE = GetModuleHandleW(ptr::null());
    if hinstance.is_null() {
        let msg = format!("GetModuleHandleW failed (error {})", GetLastError());
        let _ = ready.send(Err(msg.clone()));
        bail!(msg);
    }

    // Message-only window to receive WM_INPUT (raw mouse input).
    let class_name: Vec<u16> = "WifiHidRawInputWindow\0".encode_utf16().collect();
    let mut wc: WNDCLASSEXW = std::mem::zeroed();
    wc.cbSize = size_of::<WNDCLASSEXW>() as u32;
    wc.lpfnWndProc = Some(wnd_proc);
    wc.hInstance = hinstance;
    wc.lpszClassName = class_name.as_ptr();
    let atom = RegisterClassExW(&wc);
    if atom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS {
        let msg = format!("RegisterClassExW failed (error {})", GetLastError());
        let _ = ready.send(Err(msg.clone()));
        bail!(msg);
    }
    let hwnd = CreateWindowExW(
        0,
        class_name.as_ptr(),
        class_name.as_ptr(),
        0,
        0,
        0,
        0,
        0,
        HWND_MESSAGE,
        ptr::null_mut(),
        hinstance,
        ptr::null(),
    );
    if hwnd.is_null() {
        let msg = format!("CreateWindowExW failed (error {})", GetLastError());
        UnregisterClassW(class_name.as_ptr(), hinstance);
        let _ = ready.send(Err(msg.clone()));
        bail!(msg);
    }

    let mut mouse_registered = false;
    let mut hook: HHOOK = ptr::null_mut();
    let mut setup_error: Option<String> = None;

    if opts.mouse {
        let dev = RAWINPUTDEVICE {
            usUsagePage: 0x01, // Generic Desktop
            usUsage: 0x02,     // Mouse
            dwFlags: RIDEV_INPUTSINK,
            hwndTarget: hwnd,
        };
        if RegisterRawInputDevices(&dev, 1, size_of::<RAWINPUTDEVICE>() as u32) == 0 {
            setup_error = Some(format!(
                "RegisterRawInputDevices(mouse) failed (error {})",
                GetLastError()
            ));
        } else {
            mouse_registered = true;
        }
    }
    if setup_error.is_none() && opts.keyboard {
        hook = SetWindowsHookExW(WH_KEYBOARD_LL, Some(keyboard_hook), hinstance, 0);
        if hook.is_null() {
            setup_error = Some(format!(
                "SetWindowsHookExW(WH_KEYBOARD_LL) failed (error {})",
                GetLastError()
            ));
        }
    }
    if let Some(err) = setup_error {
        if mouse_registered {
            let dev = RAWINPUTDEVICE {
                usUsagePage: 0x01,
                usUsage: 0x02,
                dwFlags: RIDEV_REMOVE,
                hwndTarget: ptr::null_mut(),
            };
            RegisterRawInputDevices(&dev, 1, size_of::<RAWINPUTDEVICE>() as u32);
        }
        DestroyWindow(hwnd);
        UnregisterClassW(class_name.as_ptr(), hinstance);
        let _ = ready.send(Err(err.clone()));
        bail!(err);
    }

    CAPTURE_THREAD_ID.store(GetCurrentThreadId(), Ordering::Release);
    let _ = ready.send(Ok(()));

    // Message loop: delivers WM_INPUT to wnd_proc and the low-level keyboard
    // hook callbacks to this thread. Exits when another thread posts WM_QUIT.
    let mut msg: MSG = std::mem::zeroed();
    while GetMessageW(&mut msg, ptr::null_mut(), 0, 0) > 0 {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if !hook.is_null() {
        UnhookWindowsHookEx(hook);
    }
    if mouse_registered {
        let dev = RAWINPUTDEVICE {
            usUsagePage: 0x01,
            usUsage: 0x02,
            dwFlags: RIDEV_REMOVE,
            hwndTarget: ptr::null_mut(),
        };
        RegisterRawInputDevices(&dev, 1, size_of::<RAWINPUTDEVICE>() as u32);
    }
    DestroyWindow(hwnd);
    UnregisterClassW(class_name.as_ptr(), hinstance);
    Ok(())
}

pub fn spawn(
    opts: CaptureOptions,
) -> Result<(
    CaptureSession,
    tokio::sync::mpsc::UnboundedReceiver<InputEvent>,
)> {
    let (tx, rx) = tokio::sync::mpsc::unbounded_channel::<InputEvent>();
    let (ready_tx, ready_rx) = std_mpsc::channel::<Result<(), String>>();
    let _ = EVENT_TX.set(tx.clone());
    ALLOW_INJECTED.store(opts.allow_injected, Ordering::Relaxed);
    CAPTURE_THREAD_ID.store(0, Ordering::Release);

    let tx_thread = tx.clone();
    let thread = std::thread::Builder::new()
        .name("wifihid-capture".to_string())
        .spawn(move || {
            let result = unsafe { run_capture(&opts, &ready_tx) };
            // run_capture already reported setup errors through `ready`.
            let _ = tx_thread.send(InputEvent::CaptureStopped(
                result.err().map(|e| e.to_string()),
            ));
        })
        .map_err(|e| anyhow!("failed to spawn capture thread: {e}"))?;

    match ready_rx.recv_timeout(Duration::from_secs(3)) {
        Ok(Ok(())) => {}
        Ok(Err(e)) => {
            let _ = thread.join();
            bail!("capture setup failed: {e}");
        }
        Err(_) => {
            let tid = CAPTURE_THREAD_ID.load(Ordering::Acquire);
            if tid != 0 {
                unsafe { PostThreadMessageW(tid, WM_QUIT, 0, 0) };
            }
            bail!("capture thread did not become ready in time");
        }
    }

    let stop: Box<dyn Fn() + Send + Sync> = Box::new(|| {
        let tid = CAPTURE_THREAD_ID.load(Ordering::Acquire);
        if tid != 0 {
            unsafe {
                PostThreadMessageW(tid, WM_QUIT, 0, 0);
            }
        }
    });
    Ok((
        CaptureSession {
            join: Some(thread),
            stop,
        },
        rx,
    ))
}
