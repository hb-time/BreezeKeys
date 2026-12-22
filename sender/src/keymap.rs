//! Physical key code -> HID Usage ID (Usage Page 0x07) mapping and the
//! keyboard report state machine (boot keyboard, 6KRO).
//!
//! Three lookup paths are provided:
//!   * Windows: virtual-key code (+ hardware scan code fallback). The scan
//!     code fallback matters for IMEs: when a Chinese IME is active the
//!     low-level hook can receive VK_PROCESSKEY (0xE5) instead of the real
//!     virtual key; the hardware scan code still identifies the key, so the
//!     phone's IME receives the same HID usage as a real USB keyboard.
//!   * Linux evdev key codes (KEY_*).
//!   * ASCII characters for the scripted `type` command (US layout).

use crate::hid::{
    KbdReport, MOD_LALT, MOD_LCTRL, MOD_LGUI, MOD_LSHIFT, MOD_RALT, MOD_RCTRL, MOD_RGUI, MOD_RSHIFT,
};

/// Result of translating a physical key event.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KeyAction {
    /// Updates one bit of the keyboard modifier mask (Usage Page 0x07
    /// 0xE0..0xE7).
    Modifier(u8),
    /// Presses/releases a key usage (Usage Page 0x07, 0x00..0x65).
    Usage(u8),
}

pub const KRO_LIMIT: usize = 6;

// ---------------------------------------------------------------------------
// Keyboard report state machine
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, Default)]
pub struct KeyboardState {
    modifiers: u8,
    pressed: [u8; KRO_LIMIT],
    len: usize,
}

impl KeyboardState {
    pub fn new() -> Self {
        Self::default()
    }

    #[allow(dead_code)]
    pub fn modifiers(&self) -> u8 {
        self.modifiers
    }

    pub fn pressed(&self) -> &[u8] {
        &self.pressed[..self.len]
    }

    pub fn is_full(&self) -> bool {
        self.len == KRO_LIMIT
    }

    #[allow(dead_code)]
    pub fn is_empty(&self) -> bool {
        self.modifiers == 0 && self.len == 0
    }

    /// Returns true when the modifier mask changed.
    pub fn set_modifier(&mut self, bit: u8, down: bool) -> bool {
        let before = self.modifiers;
        if down {
            self.modifiers |= bit;
        } else {
            self.modifiers &= !bit;
        }
        self.modifiers != before
    }

    /// Returns true when the report changed. Pressing an already-held key
    /// (auto-repeat) or a 7th simultaneous key (6KRO limit) returns false.
    pub fn press_usage(&mut self, usage: u8) -> bool {
        if self.pressed[..self.len].contains(&usage) {
            return false;
        }
        if self.len >= KRO_LIMIT {
            return false;
        }
        self.pressed[self.len] = usage;
        self.len += 1;
        true
    }

    /// Returns true when the report changed.
    pub fn release_usage(&mut self, usage: u8) -> bool {
        if let Some(pos) = self.pressed[..self.len].iter().position(|&u| u == usage) {
            for i in pos..self.len - 1 {
                self.pressed[i] = self.pressed[i + 1];
            }
            self.len -= 1;
            self.pressed[self.len] = 0;
            return true;
        }
        false
    }

    /// Drops every key and modifier, returning the release report to send.
    pub fn clear(&mut self) -> KbdReport {
        self.modifiers = 0;
        self.pressed = [0; KRO_LIMIT];
        self.len = 0;
        KbdReport::zero()
    }

    pub fn report(&self) -> KbdReport {
        let mut keys = [0u8; 6];
        keys[..self.len].copy_from_slice(&self.pressed[..self.len]);
        KbdReport {
            modifiers: self.modifiers,
            keys,
            len: self.len as u8,
        }
    }
}

// ---------------------------------------------------------------------------
// Windows virtual-key + scan code mapping
// ---------------------------------------------------------------------------

#[cfg_attr(not(windows), allow(dead_code))]
pub const VK_PROCESSKEY: u16 = 0xE5;

/// Windows virtual-key code -> modifier bit (left/right aware).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn vk_to_modifier(vk: u16) -> Option<u8> {
    Some(match vk {
        0x10 | 0xA0 => MOD_LSHIFT, // VK_SHIFT / VK_LSHIFT
        0xA1 => MOD_RSHIFT,        // VK_RSHIFT
        0x11 | 0xA2 => MOD_LCTRL,  // VK_CONTROL / VK_LCONTROL
        0xA3 => MOD_RCTRL,         // VK_RCONTROL
        0x12 | 0xA4 => MOD_LALT,   // VK_MENU / VK_LMENU
        0xA5 => MOD_RALT,          // VK_RMENU (AltGr)
        0x5B => MOD_LGUI,          // VK_LWIN
        0x5C => MOD_RGUI,          // VK_RWIN
        _ => return None,
    })
}

/// Windows virtual-key code -> non-modifier HID usage (US layout).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn vk_to_usage(vk: u16) -> Option<u8> {
    Some(match vk {
        // Letters A-Z -> 0x04..0x1D
        0x41..=0x5A => 0x04 + (vk - 0x41) as u8,
        // Digits 1..9, 0 (top row)
        0x31..=0x39 => 0x1E + (vk - 0x31) as u8,
        0x30 => 0x27,
        // Function keys F1..F12 -> 0x3A..0x45. F13..F24 (0x68..0x73) are outside
        // the 0x00..0x65 usage range of the 63-byte keyboard descriptor and are
        // therefore not forwarded.
        0x70..=0x7B => 0x3A + (vk - 0x70) as u8,
        // Editing / navigation
        0x08 => 0x2A, // Backspace
        0x09 => 0x2B, // Tab
        0x0D => 0x28, // Enter
        0x13 => 0x48, // Pause
        0x14 => 0x39, // Caps Lock
        0x1B => 0x29, // Escape
        0x20 => 0x2C, // Space
        0x21 => 0x4B, // Page Up
        0x22 => 0x4E, // Page Down
        0x23 => 0x4D, // End
        0x24 => 0x4A, // Home
        0x25 => 0x50, // Left
        0x26 => 0x52, // Up
        0x27 => 0x4F, // Right
        0x28 => 0x51, // Down
        0x2C => 0x46, // Print Screen
        0x2D => 0x49, // Insert
        0x2E => 0x4C, // Delete (VK_HELP 0x2F maps to usage 0x75 which is outside the descriptor range)
        0x5D => 0x65, // Application / Menu
        0x90 => 0x53, // Num Lock
        0x91 => 0x47, // Scroll Lock
        // OEM punctuation (US layout)
        0xBA => 0x33, // ; :
        0xBB => 0x2E, // = +
        0xBC => 0x36, // , <
        0xBD => 0x2D, // - _
        0xBE => 0x37, // . >
        0xBF => 0x38, // / ?
        0xC0 => 0x35, // ` ~
        0xDB => 0x2F, // [ {
        0xDC => 0x31, // \ |
        0xDD => 0x30, // ] }
        0xDE => 0x34, // ' "
        0xE2 => 0x64, // Non-US \ | (OEM_102)
        // Numeric keypad
        0x60 => 0x62,                            // Numpad 0
        0x61..=0x69 => 0x59 + (vk - 0x61) as u8, // Numpad 1..9
        0x6A => 0x55,                            // Multiply
        0x6B => 0x57,                            // Add
        // 0x6C VK_SEPARATOR (keypad comma, usage 0x85) is outside 0x00..0x65: not forwarded.
        0x6D => 0x56, // Subtract
        0x6E => 0x63, // Decimal
        0x6F => 0x54, // Divide
        _ => return None,
    })
}

/// PS/2 Set 1 make code (as delivered in KBDLLHOOKSTRUCT.scanCode) -> HID usage.
/// Only non-modifier usages are returned; modifiers are handled by the caller.
#[cfg_attr(not(windows), allow(dead_code))]
pub fn scan_to_usage(scan: u8, extended: bool) -> Option<u8> {
    if extended {
        return Some(match scan {
            0x1C => 0x58, // Numpad Enter
            0x35 => 0x54, // Numpad /
            0x37 => 0x46, // Print Screen
            0x47 => 0x4A, // Home
            0x48 => 0x52, // Up
            0x49 => 0x4B, // Page Up
            0x4B => 0x50, // Left
            0x4D => 0x4F, // Right
            0x4F => 0x4D, // End
            0x50 => 0x51, // Down
            0x51 => 0x4E, // Page Down
            0x52 => 0x49, // Insert
            0x53 => 0x4C, // Delete
            0x5D => 0x65, // Application
            _ => return None,
        });
    }
    Some(match scan {
        0x01 => 0x29, // Esc
        0x02 => 0x1E, // 1 !
        0x03 => 0x1F, // 2 @
        0x04 => 0x20, // 3 #
        0x05 => 0x21, // 4 $
        0x06 => 0x22, // 5 %
        0x07 => 0x23, // 6 ^
        0x08 => 0x24, // 7 &
        0x09 => 0x25, // 8 *
        0x0A => 0x26, // 9 (
        0x0B => 0x27, // 0 )
        0x0C => 0x2D, // - _
        0x0D => 0x2E, // = +
        0x0E => 0x2A, // Backspace
        0x0F => 0x2B, // Tab
        0x10 => 0x14, // Q
        0x11 => 0x1A, // W
        0x12 => 0x08, // E
        0x13 => 0x15, // R
        0x14 => 0x17, // T
        0x15 => 0x1C, // Y
        0x16 => 0x18, // U
        0x17 => 0x0C, // I
        0x18 => 0x12, // O
        0x19 => 0x13, // P
        0x1A => 0x2F, // [ {
        0x1B => 0x30, // ] }
        0x1C => 0x28, // Enter
        0x1E => 0x04, // A
        0x1F => 0x16, // S
        0x20 => 0x07, // D
        0x21 => 0x09, // F
        0x22 => 0x0A, // G
        0x23 => 0x0B, // H
        0x24 => 0x0D, // J
        0x25 => 0x0E, // K
        0x26 => 0x0F, // L
        0x27 => 0x33, // ; :
        0x28 => 0x34, // ' "
        0x29 => 0x35, // ` ~
        0x2B => 0x31, // \ |
        0x2C => 0x1D, // Z
        0x2D => 0x1B, // X
        0x2E => 0x06, // C
        0x2F => 0x19, // V
        0x30 => 0x05, // B
        0x31 => 0x11, // N
        0x32 => 0x10, // M
        0x33 => 0x36, // , <
        0x34 => 0x37, // . >
        0x35 => 0x38, // / ?
        0x37 => 0x55, // Numpad *
        0x39 => 0x2C, // Space
        0x3A => 0x39, // Caps Lock
        0x3B => 0x3A, // F1
        0x3C => 0x3B, // F2
        0x3D => 0x3C, // F3
        0x3E => 0x3D, // F4
        0x3F => 0x3E, // F5
        0x40 => 0x3F, // F6
        0x41 => 0x40, // F7
        0x42 => 0x41, // F8
        0x43 => 0x42, // F9
        0x44 => 0x43, // F10
        0x45 => 0x53, // Num Lock
        0x46 => 0x47, // Scroll Lock
        0x47 => 0x5F, // Numpad 7
        0x48 => 0x60, // Numpad 8
        0x49 => 0x61, // Numpad 9
        0x4A => 0x56, // Numpad -
        0x4B => 0x5C, // Numpad 4
        0x4C => 0x5D, // Numpad 5
        0x4D => 0x5E, // Numpad 6
        0x4E => 0x57, // Numpad +
        0x4F => 0x59, // Numpad 1
        0x50 => 0x5A, // Numpad 2
        0x51 => 0x5B, // Numpad 3
        0x52 => 0x62, // Numpad 0
        0x53 => 0x63, // Numpad .
        0x57 => 0x44, // F11
        0x58 => 0x45, // F12
        _ => return None,
    })
}

/// Scan-code path including modifier keys (used when the VK is VK_PROCESSKEY
/// because an IME consumed it).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn scan_to_action(scan: u8, extended: bool) -> Option<KeyAction> {
    if extended {
        match scan {
            0x1D => return Some(KeyAction::Modifier(MOD_RCTRL)),
            0x38 => return Some(KeyAction::Modifier(MOD_RALT)),
            0x5B => return Some(KeyAction::Modifier(MOD_LGUI)),
            0x5C => return Some(KeyAction::Modifier(MOD_RGUI)),
            _ => {}
        }
    } else {
        match scan {
            0x1D => return Some(KeyAction::Modifier(MOD_LCTRL)),
            0x2A => return Some(KeyAction::Modifier(MOD_LSHIFT)),
            0x36 => return Some(KeyAction::Modifier(MOD_RSHIFT)),
            0x38 => return Some(KeyAction::Modifier(MOD_LALT)),
            _ => {}
        }
    }
    scan_to_usage(scan, extended).map(KeyAction::Usage)
}

/// Windows WH_KEYBOARD_LL event (vkCode, scanCode, LLKHF_EXTENDED) -> HID action.
/// Returns None for keys that have no representation in our boot keyboard
/// report (media keys, browser keys, ...).
#[cfg_attr(not(windows), allow(dead_code))]
pub fn vk_scan_to_action(vk: u16, scan: u8, extended: bool) -> Option<KeyAction> {
    if let Some(bit) = vk_to_modifier(vk) {
        return Some(KeyAction::Modifier(bit));
    }
    if vk == VK_PROCESSKEY {
        // IME consumed the virtual key: the hardware scan code is still valid.
        return scan_to_action(scan, extended);
    }
    if let Some(usage) = vk_to_usage(vk) {
        return Some(KeyAction::Usage(usage));
    }
    scan_to_action(scan, extended)
}

// ---------------------------------------------------------------------------
// ASCII (US layout) for the scripted `type` command
// ---------------------------------------------------------------------------

/// ASCII character -> (modifier mask, key usage).
pub fn char_to_usage(c: char) -> Option<(u8, u8)> {
    let plain = |usage: u8| Some((0u8, usage));
    let shifted = |usage: u8| Some((MOD_LSHIFT, usage));
    Some(match c {
        'a'..='z' => (0, 0x04 + (c as u8 - b'a')),
        'A'..='Z' => (MOD_LSHIFT, 0x04 + (c as u8 - b'A')),
        '1'..='9' => (0, 0x1E + (c as u8 - b'1')),
        '0' => (0, 0x27),
        ' ' => (0, 0x2C),
        '\n' => (0, 0x28),
        '\t' => (0, 0x2B),
        '!' => (MOD_LSHIFT, 0x1E),
        '@' => (MOD_LSHIFT, 0x1F),
        '#' => (MOD_LSHIFT, 0x20),
        '$' => (MOD_LSHIFT, 0x21),
        '%' => (MOD_LSHIFT, 0x22),
        '^' => (MOD_LSHIFT, 0x23),
        '&' => (MOD_LSHIFT, 0x24),
        '*' => (MOD_LSHIFT, 0x25),
        '(' => (MOD_LSHIFT, 0x26),
        ')' => (MOD_LSHIFT, 0x27),
        '-' => return plain(0x2D),
        '_' => return shifted(0x2D),
        '=' => return plain(0x2E),
        '+' => return shifted(0x2E),
        '[' => return plain(0x2F),
        '{' => return shifted(0x2F),
        ']' => return plain(0x30),
        '}' => return shifted(0x30),
        '\\' => return plain(0x31),
        '|' => return shifted(0x31),
        ';' => return plain(0x33),
        ':' => return shifted(0x33),
        '\'' => return plain(0x34),
        '"' => return shifted(0x34),
        '`' => return plain(0x35),
        '~' => return shifted(0x35),
        ',' => return plain(0x36),
        '<' => return shifted(0x36),
        '.' => return plain(0x37),
        '>' => return shifted(0x37),
        '/' => return plain(0x38),
        '?' => return shifted(0x38),
        _ => return None,
    })
}

// ---------------------------------------------------------------------------
// Linux evdev key codes (linux/input-event-codes.h) -> HID action
// ---------------------------------------------------------------------------

/// evdev KEY_* / BTN_* code (mouse buttons are handled by the evdev capture
/// layer, not here) -> HID action.
#[allow(dead_code)]
pub fn evdev_to_action(code: u32) -> Option<KeyAction> {
    use KeyAction::*;
    Some(match code {
        // Modifiers
        29 => Modifier(MOD_LCTRL),  // KEY_LEFTCTRL
        42 => Modifier(MOD_LSHIFT), // KEY_LEFTSHIFT
        56 => Modifier(MOD_LALT),   // KEY_LEFTALT
        125 => Modifier(MOD_LGUI),  // KEY_LEFTMETA
        97 => Modifier(MOD_RCTRL),  // KEY_RIGHTCTRL
        54 => Modifier(MOD_RSHIFT), // KEY_RIGHTSHIFT
        100 => Modifier(MOD_RALT),  // KEY_RIGHTALT
        126 => Modifier(MOD_RGUI),  // KEY_RIGHTMETA
        // Letters
        30 => Usage(0x04), // A
        48 => Usage(0x05), // B
        46 => Usage(0x06), // C
        32 => Usage(0x07), // D
        18 => Usage(0x08), // E
        33 => Usage(0x09), // F
        34 => Usage(0x0A), // G
        35 => Usage(0x0B), // H
        23 => Usage(0x0C), // I
        36 => Usage(0x0D), // J
        37 => Usage(0x0E), // K
        38 => Usage(0x0F), // L
        50 => Usage(0x10), // M
        49 => Usage(0x11), // N
        24 => Usage(0x12), // O
        25 => Usage(0x13), // P
        16 => Usage(0x14), // Q
        19 => Usage(0x15), // R
        31 => Usage(0x16), // S
        20 => Usage(0x17), // T
        22 => Usage(0x18), // U
        47 => Usage(0x19), // V
        17 => Usage(0x1A), // W
        45 => Usage(0x1B), // X
        21 => Usage(0x1C), // Y
        44 => Usage(0x1D), // Z
        // Digits (top row)
        2 => Usage(0x1E),  // 1
        3 => Usage(0x1F),  // 2
        4 => Usage(0x20),  // 3
        5 => Usage(0x21),  // 4
        6 => Usage(0x22),  // 5
        7 => Usage(0x23),  // 6
        8 => Usage(0x24),  // 7
        9 => Usage(0x25),  // 8
        10 => Usage(0x26), // 9
        11 => Usage(0x27), // 0
        // Editing / navigation
        1 => Usage(0x29),  // ESC
        14 => Usage(0x2A), // BACKSPACE
        15 => Usage(0x2B), // TAB
        28 => Usage(0x28), // ENTER
        57 => Usage(0x2C), // SPACE
        12 => Usage(0x2D), // MINUS
        13 => Usage(0x2E), // EQUAL
        26 => Usage(0x2F), // LEFTBRACE
        27 => Usage(0x30), // RIGHTBRACE
        43 => Usage(0x31), // BACKSLASH
        39 => Usage(0x33), // SEMICOLON
        40 => Usage(0x34), // APOSTROPHE
        41 => Usage(0x35), // GRAVE
        51 => Usage(0x36), // COMMA
        52 => Usage(0x37), // DOT
        53 => Usage(0x38), // SLASH
        58 => Usage(0x39), // CAPSLOCK
        59 => Usage(0x3A), // F1
        60 => Usage(0x3B),
        61 => Usage(0x3C),
        62 => Usage(0x3D),
        63 => Usage(0x3E),
        64 => Usage(0x3F),
        65 => Usage(0x40),
        66 => Usage(0x41),
        67 => Usage(0x42),
        68 => Usage(0x43),  // F10
        87 => Usage(0x44),  // F11
        88 => Usage(0x45),  // F12 (F13..F24 are outside the 0x00..0x65 descriptor range)
        99 => Usage(0x46),  // SYSRQ / Print Screen
        70 => Usage(0x47),  // SCROLLLOCK
        119 => Usage(0x48), // PAUSE
        110 => Usage(0x49), // INSERT
        102 => Usage(0x4A), // HOME
        104 => Usage(0x4B), // PAGEUP
        111 => Usage(0x4C), // DELETE
        107 => Usage(0x4D), // END
        109 => Usage(0x4E), // PAGEDOWN
        106 => Usage(0x4F), // RIGHT
        105 => Usage(0x50), // LEFT
        108 => Usage(0x51), // DOWN
        103 => Usage(0x52), // UP
        69 => Usage(0x53),  // NUMLOCK
        98 => Usage(0x54),  // KPSLASH
        55 => Usage(0x55),  // KPASTERISK
        74 => Usage(0x56),  // KPMINUS
        78 => Usage(0x57),  // KPPLUS
        96 => Usage(0x58),  // KPENTER
        79 => Usage(0x59),  // KP1
        80 => Usage(0x5A),  // KP2
        81 => Usage(0x5B),  // KP3
        75 => Usage(0x5C),  // KP4
        76 => Usage(0x5D),  // KP5
        77 => Usage(0x5E),  // KP6
        71 => Usage(0x5F),  // KP7
        72 => Usage(0x60),  // KP8
        73 => Usage(0x61),  // KP9
        82 => Usage(0x62),  // KP0
        83 => Usage(0x63),  // KPDOT
        86 => Usage(0x64),  // KEY_102ND (Non-US \ |)
        127 => Usage(0x65), // KEY_COMPOSE (Menu)
        // KEY_KPCOMMA (84, usage 0x85) and media/consumer keys are outside the
        // 0x00..0x65 keyboard usage range of our descriptor.
        _ => return None,
    })
}

/// Inverse of [`evdev_to_action`]: HID keyboard usage (modifiers 0xE0..0xE7,
/// keys 0x04..0x65) -> Linux evdev key code (KEY_*). Used by the Linux target
/// (`/dev/uinput` injection).
#[allow(dead_code)]
pub fn usage_to_evdev(usage: u8) -> Option<u32> {
    let modifiers = [
        MOD_LCTRL, MOD_LSHIFT, MOD_LALT, MOD_LGUI, MOD_RCTRL, MOD_RSHIFT, MOD_RALT, MOD_RGUI,
    ];
    if (0xE0..=0xE7).contains(&usage) {
        let want = KeyAction::Modifier(modifiers[(usage - 0xE0) as usize]);
        for code in 0..=0x2ffu32 {
            if evdev_to_action(code) == Some(want) {
                return Some(code);
            }
        }
        return None;
    }
    let want = KeyAction::Usage(usage);
    for code in 0..=0x2ffu32 {
        if evdev_to_action(code) == Some(want) {
            return Some(code);
        }
    }
    // USB HID "Keyboard Non-US # and ~" (0x32) is not produced by any evdev
    // code in the US-layout table above; inject it as KEY_BACKSLASH (43) so
    // every usage in the descriptor range has a Linux key code.
    match usage {
        0x32 => Some(43),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hid::{MOD_LSHIFT, MOD_RALT};

    #[test]
    fn windows_vk_letters_digits_and_modifiers() {
        assert_eq!(
            vk_scan_to_action(0x41, 0x1E, false),
            Some(KeyAction::Usage(0x04))
        ); // A
        assert_eq!(
            vk_scan_to_action(0x4F, 0x18, false),
            Some(KeyAction::Usage(0x12))
        ); // O
        assert_eq!(
            vk_scan_to_action(0x4B, 0x25, false),
            Some(KeyAction::Usage(0x0E))
        ); // K
        assert_eq!(
            vk_scan_to_action(0x5A, 0x2C, false),
            Some(KeyAction::Usage(0x1D))
        ); // Z
        assert_eq!(
            vk_scan_to_action(0x31, 0x02, false),
            Some(KeyAction::Usage(0x1E))
        ); // 1
        assert_eq!(
            vk_scan_to_action(0x30, 0x0B, false),
            Some(KeyAction::Usage(0x27))
        ); // 0
        assert_eq!(
            vk_scan_to_action(0xA0, 0x2A, false),
            Some(KeyAction::Modifier(MOD_LSHIFT))
        );
        assert_eq!(
            vk_scan_to_action(0xA1, 0x36, false),
            Some(KeyAction::Modifier(MOD_RSHIFT))
        );
        assert_eq!(
            vk_scan_to_action(0xA2, 0x1D, false),
            Some(KeyAction::Modifier(MOD_LCTRL))
        );
        assert_eq!(
            vk_scan_to_action(0xA3, 0x1D, true),
            Some(KeyAction::Modifier(MOD_RCTRL))
        );
        assert_eq!(
            vk_scan_to_action(0xA4, 0x38, false),
            Some(KeyAction::Modifier(MOD_LALT))
        );
        assert_eq!(
            vk_scan_to_action(0xA5, 0x38, true),
            Some(KeyAction::Modifier(MOD_RALT))
        );
        assert_eq!(
            vk_scan_to_action(0x5B, 0x5B, true),
            Some(KeyAction::Modifier(MOD_LGUI))
        );
        assert_eq!(
            vk_scan_to_action(0x5C, 0x5C, true),
            Some(KeyAction::Modifier(MOD_RGUI))
        );
        // Generic modifier VKs map to the left variant.
        assert_eq!(
            vk_scan_to_action(0x10, 0x2A, false),
            Some(KeyAction::Modifier(MOD_LSHIFT))
        );
        assert_eq!(
            vk_scan_to_action(0x11, 0x1D, false),
            Some(KeyAction::Modifier(MOD_LCTRL))
        );
        assert_eq!(
            vk_scan_to_action(0x12, 0x38, false),
            Some(KeyAction::Modifier(MOD_LALT))
        );
    }

    #[test]
    fn windows_vk_special_keys_and_punctuation() {
        assert_eq!(vk_to_usage(0x0D), Some(0x28)); // Enter
        assert_eq!(vk_to_usage(0x1B), Some(0x29)); // Esc
        assert_eq!(vk_to_usage(0x08), Some(0x2A)); // Backspace
        assert_eq!(vk_to_usage(0x09), Some(0x2B)); // Tab
        assert_eq!(vk_to_usage(0x20), Some(0x2C)); // Space
        assert_eq!(vk_to_usage(0x70), Some(0x3A)); // F1
        assert_eq!(vk_to_usage(0x7B), Some(0x45)); // F12
        assert_eq!(vk_to_usage(0x7C), None); // F13 is outside 0x00..0x65
        assert_eq!(vk_to_usage(0x87), None); // F24
        assert_eq!(vk_to_usage(0x6C), None); // Keypad comma (0x85) is outside 0x00..0x65
        assert_eq!(vk_to_usage(0x25), Some(0x50)); // Left
        assert_eq!(vk_to_usage(0x26), Some(0x52)); // Up
        assert_eq!(vk_to_usage(0x27), Some(0x4F)); // Right
        assert_eq!(vk_to_usage(0x28), Some(0x51)); // Down
        assert_eq!(vk_to_usage(0x2E), Some(0x4C)); // Delete
        assert_eq!(vk_to_usage(0xBA), Some(0x33)); // ; :
        assert_eq!(vk_to_usage(0xBF), Some(0x38)); // / ?
        assert_eq!(vk_to_usage(0xDE), Some(0x34)); // ' "
        assert_eq!(vk_to_usage(0xC0), Some(0x35)); // ` ~
        assert_eq!(vk_to_usage(0xDB), Some(0x2F)); // [ {
        assert_eq!(vk_to_usage(0xDD), Some(0x30)); // ] }
        assert_eq!(vk_to_usage(0xDE), Some(0x34));
        assert_eq!(vk_to_usage(0x6F), Some(0x54)); // Numpad /
        assert_eq!(vk_to_usage(0x60), Some(0x62)); // Numpad 0
        assert_eq!(vk_to_usage(0x61), Some(0x59)); // Numpad 1
        assert_eq!(vk_to_usage(0x69), Some(0x61)); // Numpad 9
        assert_eq!(vk_to_usage(0x14), Some(0x39)); // Caps Lock
        assert_eq!(vk_to_usage(0x5D), Some(0x65)); // Application
        assert_eq!(vk_to_usage(0xAD), None); // Volume mute is a consumer key: not in the 6KRO report
    }

    #[test]
    fn ime_process_key_falls_back_to_hardware_scan_code() {
        // 0xE5 = VK_PROCESSKEY. Physical 'N' has scan code 0x31; 'O' is 0x18; 'K' is 0x25.
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x31, false),
            Some(KeyAction::Usage(0x11))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x18, false),
            Some(KeyAction::Usage(0x12))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x25, false),
            Some(KeyAction::Usage(0x0E))
        );
        // Scan fallback also knows modifiers and extended keys.
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x2A, false),
            Some(KeyAction::Modifier(MOD_LSHIFT))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x1D, true),
            Some(KeyAction::Modifier(MOD_RCTRL))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x1C, true),
            Some(KeyAction::Usage(0x58))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x48, true),
            Some(KeyAction::Usage(0x52))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x53, true),
            Some(KeyAction::Usage(0x4C))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x1C, false),
            Some(KeyAction::Usage(0x28))
        );
        assert_eq!(
            vk_scan_to_action(VK_PROCESSKEY, 0x39, false),
            Some(KeyAction::Usage(0x2C))
        );
    }

    #[test]
    fn scan_code_table_covers_the_main_block() {
        assert_eq!(scan_to_usage(0x1E, false), Some(0x04)); // A
        assert_eq!(scan_to_usage(0x12, false), Some(0x08)); // E
        assert_eq!(scan_to_usage(0x24, false), Some(0x0D)); // J
        assert_eq!(scan_to_usage(0x32, false), Some(0x10)); // M
        assert_eq!(scan_to_usage(0x1C, false), Some(0x28)); // Enter
        assert_eq!(scan_to_usage(0x0E, false), Some(0x2A)); // Backspace
        assert_eq!(scan_to_usage(0x0F, false), Some(0x2B)); // Tab
        assert_eq!(scan_to_usage(0x0C, false), Some(0x2D)); // - _
        assert_eq!(scan_to_usage(0x2B, false), Some(0x31)); // \ |
        assert_eq!(scan_to_usage(0x35, false), Some(0x38)); // / ?
        assert_eq!(scan_to_usage(0x3A, false), Some(0x39)); // Caps Lock
        assert_eq!(scan_to_usage(0x58, false), Some(0x45)); // F12
        assert_eq!(scan_to_usage(0x1C, true), Some(0x58)); // Numpad Enter
        assert_eq!(scan_to_usage(0x35, true), Some(0x54)); // Numpad /
        assert_eq!(scan_to_usage(0x37, true), Some(0x46)); // Print Screen
        assert_eq!(scan_to_usage(0x53, true), Some(0x4C)); // Delete
        assert_eq!(scan_to_usage(0x5D, true), Some(0x65)); // Application
        assert_eq!(scan_to_usage(0x7F, false), None);
    }

    #[test]
    fn ascii_char_map_is_us_layout() {
        assert_eq!(char_to_usage('o'), Some((0, 0x12)));
        assert_eq!(char_to_usage('k'), Some((0, 0x0E)));
        assert_eq!(char_to_usage('A'), Some((MOD_LSHIFT, 0x04)));
        assert_eq!(char_to_usage('0'), Some((0, 0x27)));
        assert_eq!(char_to_usage('1'), Some((0, 0x1E)));
        assert_eq!(char_to_usage(' '), Some((0, 0x2C)));
        assert_eq!(char_to_usage('\n'), Some((0, 0x28)));
        assert_eq!(char_to_usage('!'), Some((MOD_LSHIFT, 0x1E)));
        assert_eq!(char_to_usage('?'), Some((MOD_LSHIFT, 0x38)));
        assert_eq!(char_to_usage('/'), Some((0, 0x38)));
        assert_eq!(char_to_usage('_'), Some((MOD_LSHIFT, 0x2D)));
        assert_eq!(char_to_usage('-'), Some((0, 0x2D)));
        assert_eq!(char_to_usage('"'), Some((MOD_LSHIFT, 0x34)));
        assert_eq!(char_to_usage('~'), Some((MOD_LSHIFT, 0x35)));
        assert_eq!(char_to_usage('{'), Some((MOD_LSHIFT, 0x2F)));
        assert_eq!(char_to_usage('|'), Some((MOD_LSHIFT, 0x31)));
        assert_eq!(char_to_usage('中'), None);
        assert_eq!(char_to_usage('\u{0007}'), None);
    }

    #[test]
    fn evdev_codes_map_to_hid_usages() {
        assert_eq!(evdev_to_action(30), Some(KeyAction::Usage(0x04))); // KEY_A
        assert_eq!(evdev_to_action(24), Some(KeyAction::Usage(0x12))); // KEY_O
        assert_eq!(evdev_to_action(37), Some(KeyAction::Usage(0x0E))); // KEY_K
        assert_eq!(evdev_to_action(28), Some(KeyAction::Usage(0x28))); // KEY_ENTER
        assert_eq!(evdev_to_action(57), Some(KeyAction::Usage(0x2C))); // KEY_SPACE
        assert_eq!(evdev_to_action(42), Some(KeyAction::Modifier(MOD_LSHIFT)));
        assert_eq!(evdev_to_action(100), Some(KeyAction::Modifier(MOD_RALT)));
        assert_eq!(evdev_to_action(103), Some(KeyAction::Usage(0x52))); // KEY_UP
        assert_eq!(evdev_to_action(86), Some(KeyAction::Usage(0x64))); // KEY_102ND
        assert_eq!(evdev_to_action(0x110), None); // BTN_LEFT is not a keyboard usage
                                                  // Every mapped key usage stays inside the descriptor's 0x00..0x65 range.
        for code in 0u32..=0xFF {
            if let Some(KeyAction::Usage(u)) = evdev_to_action(code) {
                assert!(u <= 0x65, "evdev {code} mapped outside 0x00..0x65: {u:#x}");
            }
        }
    }

    #[test]
    fn every_windows_mapping_stays_inside_the_descriptor_range() {
        // The 63-byte keyboard descriptor declares usages 0x00..0x65 only.
        for vk in 0u16..=0xFF {
            if let Some(u) = vk_to_usage(vk) {
                assert!(
                    u <= 0x65,
                    "VK 0x{vk:02x} mapped outside 0x00..0x65: 0x{u:02x}"
                );
            }
        }
        for scan in 0u16..=0xFF {
            for extended in [false, true] {
                if let Some(u) = scan_to_usage(scan as u8, extended) {
                    assert!(
                        u <= 0x65,
                        "scan 0x{scan:02x} (ext={extended}) mapped outside range: 0x{u:02x}"
                    );
                }
            }
        }
    }

    #[test]
    fn keyboard_state_tracks_keys_and_modifiers() {
        let mut st = KeyboardState::new();
        assert!(st.is_empty());
        assert_eq!(st.report().to_bytes(), [0u8; 8]);

        assert!(st.press_usage(0x12)); // o
        assert!(
            !st.press_usage(0x12),
            "auto-repeat must not duplicate the usage"
        );
        assert_eq!(st.report().to_bytes(), [0, 0, 0x12, 0, 0, 0, 0, 0]);

        assert!(st.set_modifier(MOD_LSHIFT, true));
        assert!(!st.set_modifier(MOD_LSHIFT, true));
        assert_eq!(st.report().to_bytes(), [MOD_LSHIFT, 0, 0x12, 0, 0, 0, 0, 0]);

        assert!(st.release_usage(0x12));
        assert!(
            !st.release_usage(0x12),
            "releasing an unpressed key is a no-op"
        );
        assert_eq!(st.report().to_bytes(), [MOD_LSHIFT, 0, 0, 0, 0, 0, 0, 0]);

        assert!(st.set_modifier(MOD_LSHIFT, false));
        assert!(st.is_empty());
        assert_eq!(st.clear().to_bytes(), [0u8; 8]);
    }

    #[test]
    fn keyboard_state_enforces_six_key_rollover() {
        let mut st = KeyboardState::new();
        for usage in [0x04, 0x05, 0x06, 0x07, 0x08, 0x09] {
            assert!(st.press_usage(usage));
        }
        assert!(st.is_full());
        assert!(
            !st.press_usage(0x0A),
            "7th simultaneous key is dropped (6KRO)"
        );
        assert_eq!(st.pressed(), &[0x04, 0x05, 0x06, 0x07, 0x08, 0x09]);
        assert!(st.release_usage(0x05));
        assert!(st.press_usage(0x0A), "a freed slot can be reused");
        assert_eq!(st.pressed(), &[0x04, 0x06, 0x07, 0x08, 0x09, 0x0A]);
        let report = st.report();
        assert_eq!(report.len, 6);
        assert_eq!(report.to_bytes()[2..], [0x04, 0x06, 0x07, 0x08, 0x09, 0x0A]);
        assert_eq!(st.clear().to_bytes(), [0u8; 8]);
        assert!(st.is_empty());
    }

    #[test]
    fn right_alt_and_shift_combinations() {
        let mut st = KeyboardState::new();
        st.set_modifier(MOD_RALT, true);
        st.set_modifier(MOD_LSHIFT, true);
        assert_eq!(st.modifiers(), MOD_RALT | MOD_LSHIFT);
        assert_eq!(st.report().to_bytes()[0], 0x42);
    }
}
