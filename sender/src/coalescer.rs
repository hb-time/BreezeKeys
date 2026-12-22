//! 100 Hz mouse delta coalescer.
//!
//! High-rate mouse motion (up to 1000+ Hz from gaming mice / 125 Hz+ from
//! ordinary ones) is accumulated and flushed at a fixed tick (60..125 Hz,
//! default 100 Hz). Any change of the button mask is flushed IMMEDIATELY:
//!
//!   * pending motion is emitted first with the OLD button mask, so the
//!     pointer reaches the right place before the click,
//!   * then a zero-motion report with the NEW button mask is emitted.
//!
//! The same module contains the pure state machine so it can be unit tested
//! without timers or sockets.

use crate::hid::{clamp_dxy, clamp_wheel, MouseReport, BTN_MASK};

#[derive(Debug, Default)]
pub struct MouseCoalescer {
    buttons: u8,
    acc_dx: i64,
    acc_dy: i64,
    acc_wheel: i64,
    acc_hwheel: i64,
    dirty: bool,
}

impl MouseCoalescer {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn buttons(&self) -> u8 {
        self.buttons
    }

    #[allow(dead_code)]
    pub fn has_pending_motion(&self) -> bool {
        self.dirty
    }

    /// Adds relative motion / wheel deltas. Accumulation uses wide integers
    /// and is saturated only when a report is built.
    pub fn accumulate(&mut self, dx: i32, dy: i32, wheel: i32, hwheel: i32) {
        if dx == 0 && dy == 0 && wheel == 0 && hwheel == 0 {
            return;
        }
        self.acc_dx += dx as i64;
        self.acc_dy += dy as i64;
        self.acc_wheel += wheel as i64;
        self.acc_hwheel += hwheel as i64;
        self.dirty = true;
    }

    /// Changes the button mask. Returns the reports that must be sent right
    /// now, in order. No report is returned when the mask is unchanged.
    pub fn set_buttons(&mut self, buttons: u8) -> Vec<MouseReport> {
        let buttons = buttons & BTN_MASK;
        if buttons == self.buttons {
            return Vec::new();
        }
        let mut out = Vec::with_capacity(2);
        if self.dirty {
            // Flush motion first, using the button state that was active
            // while the motion happened.
            out.push(self.take_report());
        }
        self.buttons = buttons;
        out.push(MouseReport {
            buttons,
            dx: 0,
            dy: 0,
            wheel: 0,
            hwheel: 0,
        });
        out
    }

    /// Tick handler: returns Some(report) exactly when there is pending
    /// motion/wheel data to send, otherwise None (nothing is sent on an idle
    /// tick, so a still mouse produces zero traffic).
    pub fn tick(&mut self) -> Option<MouseReport> {
        if !self.dirty {
            return None;
        }
        Some(self.take_report())
    }

    fn take_report(&mut self) -> MouseReport {
        let report = MouseReport {
            buttons: self.buttons,
            dx: clamp_dxy(self.acc_dx),
            dy: clamp_dxy(self.acc_dy),
            wheel: clamp_wheel(self.acc_wheel),
            hwheel: clamp_wheel(self.acc_hwheel),
        };
        self.acc_dx = 0;
        self.acc_dy = 0;
        self.acc_wheel = 0;
        self.acc_hwheel = 0;
        self.dirty = false;
        report
    }

    /// Reports to send when the session is ending: pending motion first, then
    /// a zero-button report if a button is still held. The caller should also
    /// send a final all-zero 7-byte report (see `MouseReport::zero()`).
    pub fn release(&mut self) -> Vec<MouseReport> {
        let mut out = Vec::new();
        if self.dirty {
            out.push(self.take_report());
        }
        if self.buttons != 0 {
            self.buttons = 0;
            out.push(MouseReport::zero());
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hid::{BTN_BACK, BTN_LEFT, BTN_RIGHT};

    #[test]
    fn accumulates_motion_until_tick_and_sends_nothing_when_idle() {
        let mut c = MouseCoalescer::new();
        assert_eq!(c.tick(), None);
        c.accumulate(10, 5, 0, 0);
        c.accumulate(-3, 2, 0, 0);
        c.accumulate(0, 0, 0, 0);
        c.accumulate(0, -1, 0, 0);
        let r = c.tick().expect("pending motion must produce a report");
        assert_eq!((r.dx, r.dy, r.wheel, r.hwheel), (7, 6, 0, 0));
        assert_eq!(r.buttons, 0);
        assert_eq!(c.tick(), None, "tick without new input must be silent");
        c.accumulate(4, 0, 0, 0);
        let r = c.tick().unwrap();
        assert_eq!((r.dx, r.dy), (4, 0));
    }

    #[test]
    fn saturates_int16_and_int8_ranges() {
        let mut c = MouseCoalescer::new();
        c.accumulate(40_000, -40_000, 200, -200);
        let r = c.tick().unwrap();
        assert_eq!((r.dx, r.dy, r.wheel, r.hwheel), (32767, -32767, 127, -127));
        c.accumulate(33_000, -33_000, 0, 0);
        c.accumulate(33_000, -33_000, 0, 0);
        let r = c.tick().unwrap();
        assert_eq!((r.dx, r.dy), (32767, -32767));
    }

    #[test]
    fn wheel_and_hwheel_are_coalesced_too() {
        let mut c = MouseCoalescer::new();
        c.accumulate(0, 0, 1, 0);
        c.accumulate(0, 0, 1, -2);
        let r = c.tick().unwrap();
        assert_eq!((r.wheel, r.hwheel), (2, -2));
    }

    #[test]
    fn button_change_without_motion_emits_single_immediate_report() {
        let mut c = MouseCoalescer::new();
        let out = c.set_buttons(BTN_LEFT);
        assert_eq!(
            out,
            vec![MouseReport {
                buttons: BTN_LEFT,
                dx: 0,
                dy: 0,
                wheel: 0,
                hwheel: 0
            }]
        );
        assert_eq!(c.buttons(), BTN_LEFT);
        assert!(!c.has_pending_motion());
        assert_eq!(
            c.tick(),
            None,
            "a button-only change must not be re-sent on tick"
        );
    }

    #[test]
    fn button_change_flushes_pending_motion_first_with_old_buttons() {
        let mut c = MouseCoalescer::new();
        c.accumulate(12, -4, 0, 0);
        let out = c.set_buttons(BTN_RIGHT);
        assert_eq!(out.len(), 2, "motion report followed by the button report");
        // Motion uses the button state that was active while it happened.
        assert_eq!(
            out[0],
            MouseReport {
                buttons: 0,
                dx: 12,
                dy: -4,
                wheel: 0,
                hwheel: 0
            }
        );
        // The click itself is never delayed or merged with motion.
        assert_eq!(
            out[1],
            MouseReport {
                buttons: BTN_RIGHT,
                dx: 0,
                dy: 0,
                wheel: 0,
                hwheel: 0
            }
        );
        assert_eq!(c.buttons(), BTN_RIGHT);
        assert!(!c.has_pending_motion());

        // Now with the right button held: motion flushed with BTN_RIGHT, then release.
        c.accumulate(5, 0, 0, 0);
        c.accumulate(5, 0, 0, 0);
        let out = c.set_buttons(0);
        assert_eq!(
            out,
            vec![
                MouseReport {
                    buttons: BTN_RIGHT,
                    dx: 10,
                    dy: 0,
                    wheel: 0,
                    hwheel: 0
                },
                MouseReport {
                    buttons: 0,
                    dx: 0,
                    dy: 0,
                    wheel: 0,
                    hwheel: 0
                },
            ]
        );
    }

    #[test]
    fn rapid_click_press_release_never_swallowed() {
        let mut c = MouseCoalescer::new();
        c.accumulate(3, 3, 0, 0);
        let mut sent = Vec::new();
        sent.extend(c.set_buttons(BTN_LEFT)); // press
        sent.extend(c.set_buttons(0)); // release arrives before the next tick
        assert_eq!(sent.len(), 3);
        assert_eq!(
            sent[0],
            MouseReport {
                buttons: 0,
                dx: 3,
                dy: 3,
                wheel: 0,
                hwheel: 0
            }
        );
        assert_eq!(sent[1].buttons, BTN_LEFT);
        assert_eq!(sent[2].buttons, 0);
        assert!(sent[1].dx == 0 && sent[1].dy == 0 && sent[2].dx == 0 && sent[2].dy == 0);
        assert_eq!(c.tick(), None);
    }

    #[test]
    fn setting_same_buttons_is_a_no_op() {
        let mut c = MouseCoalescer::new();
        assert!(c.set_buttons(BTN_LEFT).len() == 1);
        assert!(c.set_buttons(BTN_LEFT).is_empty());
        c.accumulate(1, 1, 0, 0);
        assert!(c.set_buttons(BTN_LEFT).is_empty());
        assert!(
            c.has_pending_motion(),
            "motion must stay queued for the tick"
        );
    }

    #[test]
    fn reserved_button_bits_are_ignored() {
        let mut c = MouseCoalescer::new();
        let out = c.set_buttons(0xFF);
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].buttons, BTN_MASK);
        assert!(c.set_buttons(BTN_LEFT | BTN_BACK | 0xE0).is_empty() == false); // L + Back is new
        assert_eq!(c.buttons(), BTN_LEFT | BTN_BACK);
    }

    #[test]
    fn release_flushes_motion_then_zeroes_held_buttons() {
        let mut c = MouseCoalescer::new();
        assert!(c.release().is_empty());

        c.set_buttons(BTN_LEFT);
        c.accumulate(9, 9, 0, 0);
        let out = c.release();
        assert_eq!(out.len(), 2);
        assert_eq!(
            out[0],
            MouseReport {
                buttons: BTN_LEFT,
                dx: 9,
                dy: 9,
                wheel: 0,
                hwheel: 0
            }
        );
        assert_eq!(out[1], MouseReport::zero());
        assert!(c.release().is_empty());
    }

    #[test]
    fn still_mouse_does_not_keep_producing_reports() {
        let mut c = MouseCoalescer::new();
        for _ in 0..50 {
            assert_eq!(c.tick(), None);
        }
        c.accumulate(1, 0, 0, 0);
        assert!(c.tick().is_some());
        for _ in 0..50 {
            assert_eq!(c.tick(), None);
        }
    }
}
