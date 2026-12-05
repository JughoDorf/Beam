use super::{CLOSE, DETACH_DISPLAY, DISPLAY_SHIFT, FULLSCREEN, INPUT_FAILED, MODE_CHANGED};

pub(super) const KEY: u32 = 1;
pub(super) const MOTION: u32 = 2;
pub(super) const BUTTON: u32 = 3;
pub(super) const WHEEL: u32 = 4;
pub(super) const FOCUS_LOST: u32 = 5;
pub(super) const FOCUS_GAINED: u32 = 6;
pub(super) const POINTER_LEAVE: u32 = 7;

pub(super) const DOWN: u32 = 1;
pub(super) const REPEAT: u32 = 2;
pub(super) const OUTSIDE_WINDOW: u32 = 4;
pub(super) const DESKTOP_POINT: u32 = 8;
pub(super) const CTRL: u32 = 0x02;
pub(super) const SHORTCUT_MODIFIERS: u32 = 0x07; // Shift, Ctrl, Alt

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(super) struct Event {
    pub kind: u32,
    pub code: u32,
    pub modifiers: u32,
    pub flags: u32,
    pub x: f32,
    pub y: f32,
    pub dx: f32,
    pub dy: f32,
    pub width: i32,
    pub height: i32,
    pub desktop_x: i32,
    pub desktop_y: i32,
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Packet {
    Key {
        code: u8,
        down: bool,
        modifiers: u8,
        flags: u8,
    },
    Pointer(i16, i16, i16, i16),
    Relative(i16, i16),
    Button {
        button: u8,
        down: bool,
    },
    Scroll(i16, i16),
}

unsafe extern "C" {
    fn LiSendKeyboardEvent2(key: i16, action: u8, modifiers: u8, flags: u8) -> i32;
    fn LiSendMousePositionEvent(x: i16, y: i16, width: i16, height: i16) -> i32;
    fn LiSendMouseMoveEvent(dx: i16, dy: i16) -> i32;
    fn LiSendMouseButtonEvent(action: u8, button: i32) -> i32;
    fn LiSendHighResScrollEvent(delta: i16) -> i32;
    fn LiSendHighResHScrollEvent(delta: i16) -> i32;
}

impl Packet {
    pub fn send(self) -> bool {
        crate::transport::send(false, || unsafe {
            match self {
                Self::Key {
                    code,
                    down,
                    modifiers,
                    flags,
                } => LiSendKeyboardEvent2(
                    (0x8000_u16 | u16::from(code)) as i16,
                    if down { 0x03 } else { 0x04 },
                    modifiers,
                    flags,
                ),
                Self::Pointer(x, y, width, height) => LiSendMousePositionEvent(x, y, width, height),
                Self::Button { button, down } => {
                    LiSendMouseButtonEvent(if down { 0x07 } else { 0x08 }, i32::from(button))
                }
                Self::Scroll(horizontal, vertical) => {
                    let v = if vertical == 0 {
                        0
                    } else {
                        LiSendHighResScrollEvent(vertical)
                    };
                    let h = if horizontal == 0 {
                        0
                    } else {
                        LiSendHighResHScrollEvent(horizontal)
                    };
                    if v == 0 { h } else { v }
                }
                Self::Relative(x, y) => LiSendMouseMoveEvent(x, y),
            }
        })
    }
}

#[derive(Default)]
struct ReleaseChord {
    held: u8,
    paired: bool,
    interrupted: bool,
}

impl ReleaseChord {
    fn key(&mut self, scan: u32, down: bool) -> bool {
        let bit = match scan {
            224 => 1,
            226 => 2,
            _ => 0,
        };
        if down {
            if bit == 0 {
                self.interrupted |= self.held != 0;
            } else {
                self.held |= bit;
                self.paired |= self.held == 3;
            }
        } else if bit != 0 {
            self.held &= !bit;
            if self.held == 0 {
                let release = self.paired && !self.interrupted;
                *self = Self::default();
                return release;
            }
        }
        false
    }
}

pub(super) struct Input {
    pub allowed: bool,
    pub enabled: bool,
    pub relative: bool,
    pub wants_relative: bool,
    pub captured: bool,
    pub suspended: bool,
    pub exclusive: bool,
    chord: ReleaseChord,
    focused: bool,
    keys: [u8; 256],
    buttons: [bool; 5],
    pointer_inside: bool,
}

impl Input {
    pub fn focused(&self) -> bool {
        self.focused
    }

    pub fn toggle(&mut self) -> bool {
        if !self.allowed {
            return false;
        }
        self.enabled = !self.enabled;
        true
    }

    pub fn new(allowed: bool, enabled: bool, focused: bool) -> Self {
        Self {
            allowed,
            enabled: allowed && enabled,
            relative: false,
            wants_relative: false,
            captured: true,
            exclusive: false,
            chord: ReleaseChord::default(),
            suspended: false,
            focused,
            keys: [0; 256],
            buttons: [false; 5],
            pointer_inside: false,
        }
    }

    pub fn handle(&mut self, event: &Event, mut send: impl FnMut(Packet) -> bool) -> i32 {
        match event.kind {
            FOCUS_LOST => {
                self.focused = false;
                if self.exclusive {
                    self.captured = false;
                }
                return if self.release_all(&mut send) {
                    0
                } else {
                    INPUT_FAILED
                };
            }
            FOCUS_GAINED => self.focused = true,
            POINTER_LEAVE => self.pointer_inside = false,
            _ if !self.focused => {}
            KEY => return self.key(event, &mut send),
            _ if !self.captured || self.suspended => {}
            MOTION if self.enabled && self.relative => {
                send(Packet::Relative(
                    event.dx.round() as i16,
                    event.dy.round() as i16,
                ));
            }
            MOTION if self.enabled => {
                let inside = event.inside();
                if inside || self.pointer_inside || self.buttons.contains(&true) {
                    if let Some(position) = event.position() {
                        send(position);
                    }
                }
                self.pointer_inside = inside;
            }
            BUTTON if self.enabled => return self.button(event, &mut send),
            WHEEL if self.enabled && (self.relative || event.inside()) => {
                let horizontal = wheel_delta(event.dx);
                let vertical = wheel_delta(event.dy);
                if horizontal != 0 || vertical != 0 {
                    if self.relative || event.position().is_some_and(&mut send) {
                        send(Packet::Scroll(horizontal, vertical));
                    }
                }
            }
            _ => {}
        }
        0
    }

    fn key(&mut self, event: &Event, send: &mut impl FnMut(Packet) -> bool) -> i32 {
        if event.flags & REPEAT != 0 {
            return 0; // The host owns typematic repeat.
        }
        let down = event.flags & DOWN != 0;
        if self.exclusive && self.enabled && self.captured && !self.suspended {
            if down && matches!(event.code, 224 | 226) && self.chord.held == 0 {
                self.chord.interrupted = self.keys.iter().any(|key| *key != 0);
            }
            if self.chord.key(event.code, down) {
                self.captured = false;
                return if self.release_all(send) {
                    MODE_CHANGED
                } else {
                    INPUT_FAILED
                };
            }
        }
        if self.enabled
            && self.captured
            && !self.suspended
            && down
            && event.code == 77
            && self.modifiers() & 6 == 6
        {
            return if self.secure_attention(send) {
                0
            } else {
                INPUT_FAILED
            };
        }
        let combo = event.modifiers & SHORTCUT_MODIFIERS == SHORTCUT_MODIFIERS;
        if down {
            let action = match (combo, event.code, self.enabled) {
                (true, 20, _) => CLOSE,
                (_, 41, false) if !self.suspended => CLOSE, // Escape in view-only.
                (true, 27, _) | (_, 68, false) => FULLSCREEN, // X / F11
                (true, 18, _) if self.allowed => MODE_CHANGED, // O
                (true, 29, _) if self.allowed && !self.exclusive => {
                    self.captured = !self.captured;
                    MODE_CHANGED
                } // Z
                (true, 16, _) if self.allowed && !self.exclusive => {
                    self.wants_relative = !self.wants_relative;
                    MODE_CHANGED
                } // M
                (true, 30..=38, _) => ((event.code - 29) as i32) << DISPLAY_SHIFT,
                (true, 58..=66, _) => {
                    (((event.code - 57) as i32) << DISPLAY_SHIFT) | DETACH_DISPLAY
                }
                _ => 0,
            };
            if action != 0 {
                if !self.release_all(send) {
                    return INPUT_FAILED;
                }
                if action == MODE_CHANGED && event.code == 18 {
                    self.enabled = !self.enabled;
                }
                return action;
            }
        }
        if !self.enabled || !self.captured || self.suspended {
            return 0;
        }
        let Some((code, flags)) = virtual_key(event.code) else {
            return 0;
        };
        let index = usize::from(code);
        if down == (self.keys[index] != 0) {
            return 0;
        }
        let flags = if down { flags } else { self.keys[index] - 1 };
        // Only report modifiers forwarded in this focus interval. A modifier
        // held while focus returned must not become a synthetic remote press.
        let modifiers = self.modifiers();
        if send(Packet::Key {
            code,
            down,
            modifiers,
            flags,
        }) {
            self.keys[index] = if down { 1 + flags } else { 0 };
        } else if !down {
            return INPUT_FAILED;
        }
        0
    }

    fn button(&mut self, event: &Event, send: &mut impl FnMut(Packet) -> bool) -> i32 {
        let Some(index) = event.code.checked_sub(1).filter(|index| *index < 5) else {
            return 0;
        };
        let index = index as usize;
        let down = event.flags & DOWN != 0;
        if down == self.buttons[index] || (down && !self.relative && !event.inside()) {
            return 0;
        }
        if !self.relative && !event.position().is_some_and(&mut *send) && down {
            return 0;
        }
        let button = event.code as u8;
        if send(Packet::Button { button, down }) {
            self.buttons[index] = down;
        } else if !down {
            return INPUT_FAILED;
        }
        0
    }

    fn modifiers(&self) -> u8 {
        let held = |a: usize, b: usize| self.keys[a] != 0 || self.keys[b] != 0;
        u8::from(held(0xa0, 0xa1))
            | (u8::from(held(0xa2, 0xa3)) << 1)
            | (u8::from(held(0xa4, 0xa5)) << 2)
            | (u8::from(held(0x5b, 0x5c)) << 3)
    }

    pub fn secure_attention(&mut self, mut send: impl FnMut(Packet) -> bool) -> bool {
        if !self.allowed || !self.enabled || !self.focused {
            return false;
        }
        // The authorized host keyboard path recognizes the standard CAD chord.
        let mut ok = true;
        let mut added = Vec::with_capacity(2);
        for (mask, code) in [(2, 0xa2), (4, 0xa4)] {
            if self.modifiers() & mask == 0 {
                if !send(Packet::Key {
                    code,
                    down: true,
                    modifiers: self.modifiers(),
                    flags: 0,
                }) {
                    ok = false;
                    break;
                }
                self.keys[usize::from(code)] = 1;
                added.push(code);
            }
        }
        if ok {
            for down in [true, false] {
                ok &= send(Packet::Key {
                    code: 0x2e,
                    down,
                    modifiers: self.modifiers(),
                    flags: 0,
                });
            }
        }
        for code in added.into_iter().rev() {
            ok &= send(Packet::Key {
                code,
                down: false,
                modifiers: self.modifiers(),
                flags: 0,
            });
            self.keys[usize::from(code)] = 0;
        }
        ok
    }

    pub fn release_all(&mut self, mut send: impl FnMut(Packet) -> bool) -> bool {
        self.chord = ReleaseChord::default();
        let mut released = true;
        for (code, held) in self.keys.iter_mut().enumerate() {
            if *held != 0 {
                released &= send(Packet::Key {
                    code: code as u8,
                    down: false,
                    modifiers: 0,
                    flags: *held - 1,
                });
                *held = 0;
            }
        }
        for (index, held) in self.buttons.iter_mut().enumerate() {
            if *held {
                released &= send(Packet::Button {
                    button: (index + 1) as u8,
                    down: false,
                });
                *held = false;
            }
        }
        self.pointer_inside = false;
        released
    }
}

impl Event {
    pub fn inside(&self) -> bool {
        self.x >= 0.0 && self.x < self.width as f32 && self.y >= 0.0 && self.y < self.height as f32
    }

    fn position(&self) -> Option<Packet> {
        let width = i16::try_from(self.width).ok()?;
        let height = i16::try_from(self.height).ok()?;
        if width < 2 || height < 2 || !self.x.is_finite() || !self.y.is_finite() {
            return None;
        }
        let x = self.x.clamp(0.0, f32::from(width - 1)) as i16;
        let y = self.y.clamp(0.0, f32::from(height - 1)) as i16;
        Some(Packet::Pointer(x, y, width, height))
    }
}

fn wheel_delta(delta: f32) -> i16 {
    (delta * 120.0).round() as i16
}

// SDL scancodes follow USB HID usages. Keep the same physical-key translation
// as the desktop client so the server can apply its own keyboard layout.
fn virtual_key(scan: u32) -> Option<(u8, u8)> {
    let code = match scan {
        4..=29 => 0x41 + scan - 4,   // A–Z
        30..=38 => 0x31 + scan - 30, // 1–9
        39 => 0x30,
        40 | 88 => 0x0d, // Enter, keypad Enter
        41 => 0x1b,
        42 => 0x08,
        43 => 0x09,
        44 => 0x20,
        45 => 0xbd,
        46 => 0xbb,
        47 => 0xdb,
        48 => 0xdd,
        49 | 50 => 0xdc,
        51 => 0xba,
        52 => 0xde,
        53 => 0xc0,
        54 => 0xbc,
        55 => 0xbe,
        56 => 0xbf,
        57 => 0x14,
        58..=69 => 0x70 + scan - 58, // F1–F12
        70 => 0x2c,
        71 => 0x91,
        72 => 0x13,
        73 => 0x2d,
        74 => 0x24,
        75 => 0x21,
        76 => 0x2e,
        77 => 0x23,
        78 => 0x22,
        79 => 0x27,
        80 => 0x25,
        81 => 0x28,
        82 => 0x26,
        83 => 0x90,
        84 => 0x6f,
        85 => 0x6a,
        86 => 0x6d,
        87 => 0x6b,
        89..=97 => 0x61 + scan - 89, // Keypad 1–9
        98 => 0x60,
        99 => 0x6e,
        100 => 0xe2,
        101 => 0x5d,
        104..=115 => 0x7c + scan - 104, // F13–F24
        116 => 0x2b,
        117 => 0x2f,
        119 => 0x29,
        133 => 0x6c,
        156 => 0x0c,
        135 => return Some((0xe2, 1)), // JIS Ro
        137 => return Some((0xdc, 1)), // JIS Yen
        144 => 0x1c,
        145 => 0x1d,
        224 => 0xa2,
        225 => 0xa0,
        226 => 0xa4,
        227 => 0x5b,
        228 => 0xa3,
        229 => 0xa1,
        230 => 0xa5,
        231 => 0x5c,
        280 => 0xaa, // Browser search
        281 => 0xac,
        282 => 0xa6,
        283 => 0xa7,
        284 => 0xa9,
        285 => 0xa8,
        286 => 0xab,
        _ => return None,
    };
    Some((code as u8, 0))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn key(code: u32, flags: u32, modifiers: u32) -> Event {
        Event {
            kind: KEY,
            code,
            flags,
            modifiers,
            ..Default::default()
        }
    }

    #[test]
    fn view_only_keeps_local_shortcuts_and_never_queues_input() {
        let mut input = Input::new(false, false, true);
        let no_input = |_| panic!("view-only sent input");
        assert_eq!(input.handle(&key(4, DOWN, 0), no_input), 0);
        assert_eq!(input.handle(&key(18, DOWN, 7), no_input), 0);
        assert_eq!(input.handle(&key(27, DOWN, 7), no_input), FULLSCREEN);
        assert_eq!(input.handle(&key(41, DOWN, 0), no_input), CLOSE);
    }

    #[test]
    fn permitted_session_can_start_in_view_and_enable_input() {
        let mut input = Input::new(true, false, true);
        input.handle(&key(4, DOWN, 0), |_| panic!("input while viewing"));
        assert!(input.toggle());
        let mut sent = Vec::new();
        input.handle(&key(4, DOWN, 0), |packet| {
            sent.push(packet);
            true
        });
        assert!(matches!(
            sent.as_slice(),
            [Packet::Key {
                code: 0x41,
                down: true,
                ..
            }]
        ));
    }

    #[test]
    fn exclusive_release_requires_both_left_modifiers_and_no_other_key() {
        for (sequence, release) in [
            (vec![224, 226], true),
            (vec![226, 224], true),
            (vec![224, 226, 4], false),
            (vec![224, 4, 226], false),
            (vec![4, 224, 226], false),
            (vec![224, 230], false),
            (vec![228, 226], false),
        ] {
            let mut input = Input::new(true, true, true);
            input.exclusive = true;
            for scan in &sequence {
                input.handle(&key(*scan, DOWN, 0), |_| true);
            }
            assert!(input.captured);
            for scan in sequence.iter().rev() {
                input.handle(&key(*scan, 0, 0), |_| true);
            }
            assert_eq!(input.captured, !release);
            assert!(input.keys.iter().all(|held| *held == 0));
        }
    }

    #[test]
    fn secure_attention_preserves_held_modifiers_and_requires_control() {
        let mut input = Input::new(true, true, true);
        input.handle(&key(224, DOWN, 0), |_| true);
        let mut sent = Vec::new();
        assert!(input.secure_attention(|p| {
            sent.push(p);
            true
        }));
        assert_eq!(sent.len(), 4);
        assert!(matches!(
            sent[1],
            Packet::Key {
                code: 0x2e,
                down: true,
                modifiers: 6,
                ..
            }
        ));
        assert_eq!(input.modifiers(), 2);
        input.enabled = false;
        assert!(!input.secure_attention(|_| panic!("view-only sent CAD")));
    }

    #[test]
    fn focus_loss_releases_keys_and_dragged_buttons_once() {
        let mut input = Input::new(true, true, true);
        let mut sent = Vec::new();
        let mut record = |packet| {
            sent.push(packet);
            true
        };
        input.handle(&key(4, DOWN, 0), &mut record);
        input.handle(&key(4, DOWN | REPEAT, 0), &mut record);
        input.handle(
            &Event {
                kind: BUTTON,
                code: 1,
                flags: DOWN,
                x: 40.0,
                y: 65.0,
                width: 1280,
                height: 720,
                ..Default::default()
            },
            &mut record,
        );
        input.handle(
            &Event {
                kind: FOCUS_LOST,
                ..Default::default()
            },
            &mut record,
        );
        input.handle(&key(4, 0, 0), &mut record);
        assert_eq!(
            sent,
            [
                Packet::Key {
                    code: b'A',
                    down: true,
                    modifiers: 0,
                    flags: 0
                },
                Packet::Pointer(40, 65, 1280, 720),
                Packet::Button {
                    button: 1,
                    down: true
                },
                Packet::Key {
                    code: b'A',
                    down: false,
                    modifiers: 0,
                    flags: 0
                },
                Packet::Button {
                    button: 1,
                    down: false
                },
            ]
        );
    }

    #[test]
    fn letterbox_ignores_new_clicks_but_allows_releasing_an_existing_drag() {
        let mut input = Input::new(true, true, true);
        let mut packets = Vec::new();
        let mut record = |packet| {
            packets.push(packet);
            true
        };
        let mut event = Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            x: -5.0,
            y: 30.0,
            width: 1280,
            height: 720,
            ..Default::default()
        };
        input.handle(&event, &mut record);
        event.x = 100.0;
        input.handle(&event, &mut record);
        event.x = 1500.0;
        event.flags = 0;
        input.handle(&event, &mut record);
        assert_eq!(
            packets,
            [
                Packet::Pointer(100, 30, 1280, 720),
                Packet::Button {
                    button: 1,
                    down: true
                },
                Packet::Pointer(1279, 30, 1280, 720),
                Packet::Button {
                    button: 1,
                    down: false
                },
            ]
        );
    }

    #[test]
    fn pause_releases_input_and_suppresses_new_keys_until_resumed() {
        let mut input = Input::new(true, true, true);
        let mut packets = Vec::new();
        let mut record = |packet| {
            packets.push(packet);
            true
        };
        input.handle(&key(225, DOWN, 1), &mut record);
        assert_eq!(input.handle(&key(18, DOWN, 7), &mut record), MODE_CHANGED);
        input.handle(&key(4, DOWN, 0), &mut record);
        assert_eq!(input.handle(&key(18, DOWN, 7), &mut record), MODE_CHANGED);
        input.handle(&key(4, DOWN, 0), &mut record);
        assert_eq!(
            packets,
            [
                Packet::Key {
                    code: 0xa0,
                    down: true,
                    modifiers: 0,
                    flags: 0
                },
                Packet::Key {
                    code: 0xa0,
                    down: false,
                    modifiers: 0,
                    flags: 0
                },
                Packet::Key {
                    code: b'A',
                    down: true,
                    modifiers: 0,
                    flags: 0
                },
            ]
        );
    }
}
