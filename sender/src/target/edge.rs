//! Screen-edge trigger for host switching.
//!
//! The PC target detects the real cursor touching the left/right edge of the
//! virtual desktop and asks the ESP controller to switch to the neighbouring
//! host (signed UDP intent, see `switch_intent.rs`). Windows-only for now: Linux
//! has no portable global cursor query, so the Linux tray exposes manual
//! "上一台/下一台" items instead.
//!
//! Guards against accidental switching:
//!  - the target must have received ESP input in the last 1.5 s (the edge
//!    gesture only applies to a cursor moved through the bridge, not the local
//!    mouse while the bridge is idle);
//!  - the latch disarms after one trigger and re-arms only after the cursor
//!    moves 24 px inward;
//!  - `TargetShared::request_host_switch` applies an 800 ms cooldown.

use std::sync::Arc;

use crate::target::TargetShared;

/// Distance (px) the cursor must move inward before another edge trigger.
pub const REARM_PX: i32 = 24;

/// Pure edge latch so the trigger logic is unit-tested on every platform.
#[derive(Debug, Clone)]
pub struct EdgeLatch {
    left: i32,
    right: i32,
    armed: bool,
}

impl EdgeLatch {
    pub fn new(left: i32, width: i32) -> Self {
        let width = width.max(1);
        Self {
            left,
            right: left + width - 1,
            armed: true,
        }
    }

    pub fn bounds(&self) -> (i32, i32) {
        (self.left, self.right)
    }

    pub fn armed(&self) -> bool {
        self.armed
    }

    /// Feeds the current cursor X. Returns -1 at the left edge, +1 at the right
    /// edge, and `None` otherwise.
    pub fn update(&mut self, x: i32) -> Option<i8> {
        if self.armed && x <= self.left + 1 {
            self.armed = false;
            return Some(-1);
        }
        if self.armed && x >= self.right - 1 {
            self.armed = false;
            return Some(1);
        }
        if x >= self.left + REARM_PX && x <= self.right - REARM_PX {
            self.armed = true;
        }
        None
    }
}

/// Starts the Windows cursor watcher. No-op on other platforms.
pub fn spawn(shared: Arc<TargetShared>) {
    #[cfg(windows)]
    {
        std::thread::Builder::new()
            .name("breezekeys-edge".into())
            .spawn(move || {
                use windows_sys::Win32::Foundation::POINT;
                use windows_sys::Win32::UI::WindowsAndMessaging::{
                    GetCursorPos, GetSystemMetrics, SM_CXVIRTUALSCREEN, SM_XVIRTUALSCREEN,
                };

                let (left, width) = unsafe {
                    (
                        GetSystemMetrics(SM_XVIRTUALSCREEN),
                        GetSystemMetrics(SM_CXVIRTUALSCREEN),
                    )
                };
                if width <= 0 {
                    println!("[edge] virtual screen width unavailable; edge switching disabled");
                    return;
                }
                let mut latch = EdgeLatch::new(left, width);
                let (l, r) = latch.bounds();
                println!("[edge] screen-edge switching armed ({l}..={r} px, re-arm {REARM_PX} px)");
                loop {
                    let mut pt = POINT { x: 0, y: 0 };
                    let ok = unsafe { GetCursorPos(&mut pt) };
                    if ok != 0 {
                        if let Some(delta) = latch.update(pt.x) {
                            // Always feed the latch so toggling edge switching
                            // off/on cannot queue up a stale trigger; only the
                            // intent send is gated.
                            if shared.edge_switch_enabled() {
                                let sent = shared.request_host_switch(delta, false);
                                println!(
                                    "[edge] cursor at screen edge -> switch {} ({})",
                                    if delta > 0 { "next" } else { "previous" },
                                    if sent { "intent sent" } else { "ignored" }
                                );
                            }
                        }
                    }
                    std::thread::sleep(std::time::Duration::from_millis(40));
                }
            })
            .ok();
    }
    #[cfg(not(windows))]
    {
        let _ = shared;
        println!("[edge] screen-edge detection is Windows-only; use the tray 上一台/下一台 items");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn left_edge_triggers_once_until_rearmed() {
        let mut latch = EdgeLatch::new(0, 1920);
        assert_eq!(latch.update(0), Some(-1));
        assert_eq!(latch.update(1), None, "still at the edge, already disarmed");
        assert_eq!(latch.update(10), None, "10 px is inside the re-arm zone");
        assert_eq!(latch.update(30), None, "re-armed, no trigger");
        assert!(latch.armed());
        assert_eq!(latch.update(0), Some(-1), "edge again after re-arm");
    }

    #[test]
    fn right_edge_triggers_next() {
        let mut latch = EdgeLatch::new(0, 1920);
        assert_eq!(latch.update(1919), Some(1));
        assert_eq!(latch.update(1918), None);
        assert_eq!(latch.update(1880), None);
        assert_eq!(latch.update(1919), Some(1));
    }

    #[test]
    fn middle_of_the_screen_never_triggers() {
        let mut latch = EdgeLatch::new(0, 1000);
        for x in [100, 400, 500, 600, 900] {
            assert_eq!(latch.update(x), None);
        }
        assert!(latch.armed());
    }

    #[test]
    fn virtual_screen_offset_is_respected() {
        // A monitor to the left of the primary: the virtual desktop starts at -1920.
        let mut latch = EdgeLatch::new(-1920, 3840);
        assert_eq!(latch.update(-1920), Some(-1), "left-most edge");
        assert_eq!(latch.update(0), None, "re-arm inside");
        assert_eq!(latch.update(1919), Some(1), "right-most edge");
        assert_eq!(latch.update(0), None);
    }
}
