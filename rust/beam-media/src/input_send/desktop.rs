use std::sync::Mutex;

use super::{
    ABSOLUTE, GEN5, INVALID, NOT_RUNNING, PEN, PEN_TOUCH, Packet, RELATIVE, RELATIVE_LEGACY,
    RELIABLE, SUCCESS, SUNSHINE, TOUCH, UNSUPPORTED, WHOLE_WHEEL_STEPS, beam_input_running,
    enqueue, enqueue_text, floats, host_supports, moving,
};

const KEYBOARD_CHANNEL: u8 = 2;
const MOUSE_CHANNEL: u8 = 3;
const PEN_CHANNEL: u8 = 4;
const TOUCH_CHANNEL: u8 = 5;
const TEXT_CHANNEL: u8 = 6;
const WHEEL_STEP: i16 = 120;

const MOD_SHIFT: u8 = 1;
const MOD_CONTROL: u8 = 2;
const MOD_ALT: u8 = 4;
const MOD_META: u8 = 8;

struct Desktop {
    pointer: [f32; 2],
    wheel: i32,
    pen_buttons: u8,
}

impl Desktop {
    const INITIAL: Self = Self {
        pointer: [0.5; 2],
        wheel: 0,
        pen_buttons: 0,
    };

    fn position(&mut self, x: i16, y: i16, width: i16, height: i16) -> i32 {
        let mut packet = Packet::with_header(ABSOLUTE, 18, MOUSE_CHANNEL, RELIABLE);
        let encoded_size = [width - 1, height - 1];
        // GFE scales against the last coordinate instead of the display dimension.
        packet.bytes[14..16].copy_from_slice(&encoded_size[0].to_be_bytes());
        packet.bytes[16..18].copy_from_slice(&encoded_size[1].to_be_bytes());
        packet.bytes[8..10].copy_from_slice(&x.to_be_bytes());
        packet.bytes[10..12].copy_from_slice(&y.to_be_bytes());
        for ((position, coordinate), end) in self.pointer.iter_mut().zip([x, y]).zip(encoded_size) {
            *position = f32::from(coordinate.clamp(0, end)) / f32::from(end.max(1));
        }
        enqueue(packet.into())
    }

    fn step_wheel(&mut self, scroll: i16, modern: bool) -> i32 {
        if self.wheel.signum() != i32::from(scroll.signum()) {
            self.wheel = 0;
        }
        self.wheel = self.wheel.saturating_add(i32::from(scroll));
        while self.wheel.unsigned_abs() >= WHEEL_STEP as u32 {
            let step = self.wheel.signum() as i16 * WHEEL_STEP;
            let result = enqueue(vertical_scroll(step, modern).into());
            if result != SUCCESS {
                return result;
            }
            self.wheel -= i32::from(step);
        }
        SUCCESS
    }
}

static DESKTOP: Mutex<Desktop> = Mutex::new(Desktop::INITIAL);
pub(super) fn reset() {
    *DESKTOP.lock().expect("desktop input") = Desktop::INITIAL;
}

#[unsafe(export_name = "LiSendMouseMoveEvent")]
extern "C" fn mouse_move(dx: i16, dy: i16) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if dx == 0 && dy == 0 {
        return SUCCESS;
    }
    let magic = if host_supports(GEN5) {
        RELATIVE
    } else {
        RELATIVE_LEGACY
    };
    let mut packet = Packet::with_header(magic, 12, MOUSE_CHANNEL, RELIABLE);
    packet.bytes[8..10].copy_from_slice(&dx.to_be_bytes());
    packet.bytes[10..12].copy_from_slice(&dy.to_be_bytes());
    enqueue(packet.into())
}

#[unsafe(export_name = "LiSendMousePositionEvent")]
extern "C" fn mouse_position(x: i16, y: i16, width: i16, height: i16) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if width <= 0 || height <= 0 {
        return INVALID;
    }
    DESKTOP
        .lock()
        .expect("desktop input")
        .position(x, y, width, height)
}

#[unsafe(export_name = "LiSendMouseMoveAsMousePositionEvent")]
extern "C" fn mouse_move_as_position(dx: i16, dy: i16, width: i16, height: i16) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if width <= 0 || height <= 0 {
        return INVALID;
    }
    let mut state = DESKTOP.lock().expect("desktop input");
    let axis = |delta: i16, size: i16, relative: f32| {
        let scaled = (relative * f32::from(size)) as i32;
        (scaled + i32::from(delta)).clamp(0, i32::from(size)) as i16
    };
    let x = axis(dx, width, state.pointer[0]);
    let y = axis(dy, height, state.pointer[1]);
    state.position(x, y, width, height)
}

#[unsafe(export_name = "LiSendMouseButtonEvent")]
extern "C" fn mouse_button(action: u8, button: i32) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    let magic = u32::from(action) + u32::from(host_supports(GEN5));
    let mut packet = Packet::with_header(magic, 9, MOUSE_CHANNEL, RELIABLE);
    packet.bytes[8] = button as u8;
    enqueue(packet.into())
}

fn keyboard_packet(key: i16, action: u8, mut modifiers: u8, flags: u8, sunshine: bool) -> Packet {
    if !sunshine {
        // Legacy hosts synthesize the wrong side of a modifier when the right
        // modifier carries its own bit. Win key events must clear the meta bit.
        modifiers = match key & 0xff {
            0x5b | 0x5c => modifiers & !MOD_META,
            0xa0 => modifiers | MOD_SHIFT,
            0xa1 => modifiers & !MOD_SHIFT,
            0xa2 => modifiers | MOD_CONTROL,
            0xa3 => modifiers & !MOD_CONTROL,
            0xa4 => modifiers | MOD_ALT,
            0xa5 => modifiers & !MOD_ALT,
            _ => modifiers,
        };
    }
    let mut packet = Packet::with_header(u32::from(action), 14, KEYBOARD_CHANNEL, RELIABLE);
    packet.bytes[8] = if sunshine { flags } else { 0 };
    packet.bytes[9..11].copy_from_slice(&key.to_le_bytes());
    packet.bytes[11] = modifiers;
    packet
}

#[unsafe(export_name = "LiSendKeyboardEvent2")]
extern "C" fn keyboard(key: i16, action: u8, modifiers: u8, flags: u8) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    enqueue(keyboard_packet(key, action, modifiers, flags, host_supports(SUNSHINE)).into())
}

#[unsafe(export_name = "LiSendKeyboardEvent")]
extern "C" fn keyboard_without_flags(key: i16, action: u8, modifiers: u8) -> i32 {
    keyboard(key, action, modifiers, 0)
}

#[unsafe(export_name = "LiSendUtf8TextEvent")]
unsafe extern "C" fn text(data: *const u8, length: u32) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    unsafe { enqueue_text(data, length, TEXT_CHANNEL, RELIABLE) }
}

fn vertical_scroll(delta: i16, modern: bool) -> Packet {
    let mut packet = Packet::with_header(9 + u32::from(modern), 14, MOUSE_CHANNEL, RELIABLE);
    let encoded = delta.to_be_bytes();
    packet.bytes[8..10].copy_from_slice(&encoded);
    packet.bytes[10..12].copy_from_slice(&encoded);
    packet
}

#[unsafe(export_name = "LiSendHighResScrollEvent")]
extern "C" fn scroll(delta: i16) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if delta == 0 {
        return SUCCESS;
    }
    let modern = host_supports(GEN5);
    if host_supports(WHOLE_WHEEL_STEPS) {
        DESKTOP
            .lock()
            .expect("desktop input")
            .step_wheel(delta, modern)
    } else {
        enqueue(vertical_scroll(delta, modern).into())
    }
}

#[unsafe(export_name = "LiSendScrollEvent")]
extern "C" fn scroll_clicks(clicks: i8) -> i32 {
    scroll(i16::from(clicks) * WHEEL_STEP)
}

#[unsafe(export_name = "LiSendHighResHScrollEvent")]
extern "C" fn scroll_horizontal(delta: i16) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !host_supports(SUNSHINE) {
        return UNSUPPORTED;
    }
    if delta == 0 {
        return SUCCESS;
    }
    let mut packet = Packet::with_header(0x5500_0001, 10, MOUSE_CHANNEL, RELIABLE);
    packet.bytes[8..10].copy_from_slice(&delta.to_be_bytes());
    enqueue(packet.into())
}

#[unsafe(export_name = "LiSendHScrollEvent")]
extern "C" fn scroll_horizontal_clicks(clicks: i8) -> i32 {
    scroll_horizontal(i16::from(clicks) * WHEEL_STEP)
}

#[unsafe(export_name = "LiSendTouchEvent")]
extern "C" fn touch(
    event: u8,
    id: u32,
    x: f32,
    y: f32,
    pressure: f32,
    major: f32,
    minor: f32,
    rotation: u16,
) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !host_supports(PEN_TOUCH) {
        return UNSUPPORTED;
    }
    let mut packet = Packet::with_header(
        TOUCH,
        36,
        TOUCH_CHANNEL,
        if moving(event) { 0 } else { RELIABLE },
    );
    packet.bytes[8] = event;
    packet.bytes[10..12].copy_from_slice(&rotation.to_le_bytes());
    packet.bytes[12..16].copy_from_slice(&id.to_le_bytes());
    floats(&mut packet.bytes[16..36], [x, y, pressure, major, minor]);
    enqueue(packet.into())
}

#[unsafe(export_name = "LiSendPenEvent")]
extern "C" fn pen(
    event: u8,
    tool: u8,
    buttons: u8,
    x: f32,
    y: f32,
    pressure: f32,
    major: f32,
    minor: f32,
    rotation: u16,
    tilt: u8,
) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !host_supports(PEN_TOUCH) {
        return UNSUPPORTED;
    }
    let mut state = DESKTOP.lock().expect("desktop input");
    let flags = if moving(event) && state.pen_buttons == buttons {
        0
    } else {
        RELIABLE
    };
    let mut packet = Packet::with_header(PEN, 36, PEN_CHANNEL, flags);
    packet.bytes[8..11].copy_from_slice(&[event, tool, buttons]);
    floats(&mut packet.bytes[12..24], [x, y, pressure]);
    packet.bytes[24..26].copy_from_slice(&rotation.to_le_bytes());
    packet.bytes[26] = tilt;
    floats(&mut packet.bytes[28..36], [major, minor]);
    let result = enqueue(packet.into());
    if result == SUCCESS {
        state.pen_buttons = buttons;
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_sunshine_keyboard_flags_and_legacy_modifier_rules() {
        let right_control = 0x80a3u16 as i16;
        let native = keyboard_packet(right_control, 3, MOD_CONTROL | MOD_ALT, 1, true);
        assert_eq!(
            &native.bytes[..14],
            &[0, 0, 0, 10, 3, 0, 0, 0, 1, 0xa3, 0x80, 6, 0, 0]
        );
        let legacy = keyboard_packet(right_control, 3, MOD_CONTROL | MOD_ALT, 1, false);
        assert_eq!(legacy.bytes[8], 0);
        assert_eq!(legacy.bytes[11], MOD_ALT);
        let legacy_win = keyboard_packet(0x5b, 3, MOD_META, 0, false);
        assert_eq!(legacy_win.bytes[11], 0);
    }

    #[test]
    fn vertical_scroll_keeps_legacy_and_modern_magic_and_big_endian_delta() {
        let old = vertical_scroll(-120, false);
        let new = vertical_scroll(-120, true);
        assert_eq!(old.magic(), 9);
        assert_eq!(new.magic(), 10);
        assert_eq!(&new.bytes[8..14], &[0xff, 0x88, 0xff, 0x88, 0, 0]);
    }
}
