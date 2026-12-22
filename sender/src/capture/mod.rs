//! System-wide keyboard / mouse capture abstraction.
//!
//! Platform backends translate raw OS events into [`InputEvent`] values and
//! send them through a tokio unbounded channel to the async forwarding loop.
//!
//!   * Windows: low-level keyboard hook (WH_KEYBOARD_LL) + Raw Input for the
//!     mouse (WM_INPUT, relative deltas & button/wheel flags).
//!   * Linux: evdev (/dev/input/event*) via poll(); needs root or membership
//!     in the "input" group.
//!   * Other platforms: `spawn` returns a clear error; the scripted
//!     `type` / `mouse` / `test` commands still work everywhere.

use crate::keymap::KeyAction;
use anyhow::Result;
use tokio::sync::mpsc::UnboundedReceiver;

#[derive(Clone, Debug)]
pub enum InputEvent {
    /// A physical key was pressed (down=true) or released (down=false).
    Key { action: KeyAction, down: bool },
    /// Relative mouse motion in device counts.
    MouseMove { dx: i32, dy: i32 },
    /// Absolute mouse button mask after a change (bit0 left .. bit4 forward).
    MouseButtons { mask: u8 },
    /// Wheel clicks (+up / -down) and horizontal wheel clicks (+right / -left).
    MouseWheel { wheel: i32, hwheel: i32 },
    /// The platform capture loop ended (None = requested, Some = error).
    CaptureStopped(Option<String>),
}

#[derive(Clone, Debug)]
pub struct CaptureOptions {
    pub keyboard: bool,
    pub mouse: bool,
    /// Forward synthetic events (SendInput / XTEST) as well. Off by default so
    /// automation tools cannot create feedback loops. (Windows only; evdev
    /// does not distinguish synthetic events.)
    #[cfg_attr(not(windows), allow(dead_code))]
    pub allow_injected: bool,
}

/// Owns the capture thread. Dropping or calling `stop()` ends it.
pub struct CaptureSession {
    join: Option<std::thread::JoinHandle<()>>,
    stop: Box<dyn Fn() + Send + Sync>,
}

impl CaptureSession {
    pub fn stop(&mut self) {
        (self.stop)();
        if let Some(handle) = self.join.take() {
            let _ = handle.join();
        }
    }
}

impl Drop for CaptureSession {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(windows)]
mod windows;

#[cfg(target_os = "linux")]
mod linux;

pub fn spawn(opts: CaptureOptions) -> Result<(CaptureSession, UnboundedReceiver<InputEvent>)> {
    #[cfg(windows)]
    {
        return windows::spawn(opts);
    }
    #[cfg(target_os = "linux")]
    {
        return linux::spawn(opts);
    }
    #[allow(unreachable_code)]
    {
        let _ = opts;
        anyhow::bail!(
            "system input capture is only implemented for Windows and Linux in this build; \
             use the scripted `type`, `mouse` and `test` commands on this platform"
        )
    }
}
