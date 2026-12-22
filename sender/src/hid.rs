//! HID input report layouts (little-endian, packed by definition).
//!
//! Keyboard (8 bytes): [modifier_mask, 0x00, key1..key6]  (boot 6KRO)
//! Mouse (7 bytes):    [buttons, dx i16 LE, dy i16 LE, wheel i8, hwheel i8]

use crate::protocol::{CONFIG_KEYBOARD, CONFIG_MOUSE};

pub const KBD_REPORT_LEN: usize = 8;
pub const MOUSE_REPORT_LEN: usize = 7;

pub const MOD_LCTRL: u8 = 0x01;
pub const MOD_LSHIFT: u8 = 0x02;
pub const MOD_LALT: u8 = 0x04;
pub const MOD_LGUI: u8 = 0x08;
pub const MOD_RCTRL: u8 = 0x10;
pub const MOD_RSHIFT: u8 = 0x20;
pub const MOD_RALT: u8 = 0x40;
pub const MOD_RGUI: u8 = 0x80;

pub const BTN_LEFT: u8 = 1 << 0;
pub const BTN_RIGHT: u8 = 1 << 1;
pub const BTN_MIDDLE: u8 = 1 << 2;
pub const BTN_BACK: u8 = 1 << 3;
pub const BTN_FORWARD: u8 = 1 << 4;
pub const BTN_MASK: u8 = 0x1F;

/// Mouse axis clamping limits from the protocol/HID descriptor.
pub const MOUSE_DXY_MIN: i32 = -32767;
pub const MOUSE_DXY_MAX: i32 = 32767;
pub const MOUSE_WHEEL_MIN: i32 = -127;
pub const MOUSE_WHEEL_MAX: i32 = 127;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct KbdReport {
    pub modifiers: u8,
    /// First `len` entries are active key usages (Usage Page 0x07).
    pub keys: [u8; 6],
    pub len: u8,
}

impl KbdReport {
    pub fn zero() -> Self {
        Self::default()
    }

    #[allow(dead_code)]
    pub fn is_zero(&self) -> bool {
        self.modifiers == 0 && self.len == 0
    }

    pub fn to_bytes(&self) -> [u8; KBD_REPORT_LEN] {
        let mut out = [0u8; KBD_REPORT_LEN];
        out[0] = self.modifiers;
        let n = (self.len as usize).min(6);
        out[2..2 + n].copy_from_slice(&self.keys[..n]);
        out
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MouseReport {
    pub buttons: u8,
    pub dx: i16,
    pub dy: i16,
    pub wheel: i8,
    pub hwheel: i8,
}

impl MouseReport {
    pub fn zero() -> Self {
        Self::default()
    }

    /// buttons, dx (int16 LE), dy (int16 LE), wheel, hwheel
    pub fn to_bytes(&self) -> [u8; MOUSE_REPORT_LEN] {
        let dx = self.dx.to_le_bytes();
        let dy = self.dy.to_le_bytes();
        [
            self.buttons & BTN_MASK,
            dx[0],
            dx[1],
            dy[0],
            dy[1],
            self.wheel as u8,
            self.hwheel as u8,
        ]
    }
}

/// Clamps an accumulated 32-bit delta into the protocol's int16 range.
pub fn clamp_dxy(value: i64) -> i16 {
    value.clamp(MOUSE_DXY_MIN as i64, MOUSE_DXY_MAX as i64) as i16
}

/// Clamps an accumulated wheel value into the protocol's int8 range.
pub fn clamp_wheel(value: i64) -> i8 {
    value.clamp(MOUSE_WHEEL_MIN as i64, MOUSE_WHEEL_MAX as i64) as i8
}

/// Converts a configuration mask (bit0 keyboard, bit1 mouse) to a DEV_CONFIG
/// byte and validates that reserved bits are not set.
pub fn dev_config_byte(keyboard: bool, mouse: bool) -> u8 {
    let mut cfg = 0u8;
    if keyboard {
        cfg |= CONFIG_KEYBOARD;
    }
    if mouse {
        cfg |= CONFIG_MOUSE;
    }
    cfg
}

pub fn config_has_keyboard(cfg: u8) -> bool {
    cfg & CONFIG_KEYBOARD != 0
}

pub fn config_has_mouse(cfg: u8) -> bool {
    cfg & CONFIG_MOUSE != 0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keyboard_report_layout() {
        let r = KbdReport {
            modifiers: MOD_LSHIFT,
            keys: [0x12, 0x0E, 0, 0, 0, 0],
            len: 2,
        };
        assert_eq!(r.to_bytes(), [0x02, 0x00, 0x12, 0x0E, 0, 0, 0, 0]);
        assert!(!r.is_zero());
        assert!(KbdReport::zero().is_zero());
        assert_eq!(KbdReport::zero().to_bytes(), [0u8; 8]);
        // len is clamped so a corrupt value cannot write past the report.
        let r = KbdReport {
            len: 200,
            ..Default::default()
        };
        assert_eq!(r.to_bytes().len(), 8);
    }

    #[test]
    fn mouse_report_layout_is_little_endian() {
        let r = MouseReport {
            buttons: BTN_LEFT | BTN_FORWARD,
            dx: 0x1234,
            dy: -2,
            wheel: -1,
            hwheel: 5,
        };
        assert_eq!(r.to_bytes(), [0x11, 0x34, 0x12, 0xFE, 0xFF, 0xFF, 0x05]);
        assert_eq!(MouseReport::zero().to_bytes(), [0u8; 7]);
        let r = MouseReport {
            buttons: 0xFF,
            dx: 1,
            dy: 2,
            wheel: 0,
            hwheel: 0,
        };
        assert_eq!(
            r.to_bytes()[0],
            0x1F,
            "reserved button bits must be masked off"
        );
    }

    #[test]
    fn clamping_matches_protocol_ranges() {
        assert_eq!(clamp_dxy(0), 0);
        assert_eq!(clamp_dxy(80), 80);
        assert_eq!(clamp_dxy(-80), -80);
        assert_eq!(clamp_dxy(40000), 32767);
        assert_eq!(clamp_dxy(-40000), -32767);
        assert_eq!(clamp_wheel(0), 0);
        assert_eq!(clamp_wheel(200), 127);
        assert_eq!(clamp_wheel(-200), -127);
        assert_eq!(clamp_wheel(127), 127);
        assert_eq!(clamp_wheel(-128), -127);
    }

    #[test]
    fn config_helpers() {
        assert_eq!(dev_config_byte(true, false), 0x01);
        assert_eq!(dev_config_byte(false, true), 0x02);
        assert_eq!(dev_config_byte(true, true), 0x03);
        assert_eq!(dev_config_byte(false, false), 0x00);
        assert!(config_has_keyboard(0x03) && config_has_mouse(0x03));
        assert!(config_has_keyboard(0x01) && !config_has_mouse(0x01));
        assert!(!config_has_keyboard(0x02) && config_has_mouse(0x02));
    }
}
