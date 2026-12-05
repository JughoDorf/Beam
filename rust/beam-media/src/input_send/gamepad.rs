use super::{
    ARRIVAL, BATTERY, CONTROLLER, CONTROLLER_LEGACY, CONTROLLER_SENSORS, CONTROLLER_TOUCH, GEN3,
    GEN5, HAPTICS, INVALID, NOT_RUNNING, Packet, RELIABLE, SENSOR, SINGLE_CONTROLLER, SUNSHINE,
    UNSUPPORTED, beam_input_running, enqueue, enqueue_arrival, floats, host_supports, moving,
};

const MAX_GAMEPADS: u8 = 16;
const GAMEPAD_CHANNEL: u8 = 16;
const SENSOR_CHANNEL: u8 = 32;
const GUIDE: u32 = 0x0400;
const MISC: u32 = 0x0020_0000;
const TOUCHPAD: u16 = 8;
const DUAL_TOUCHPAD: u16 = 0x100;

#[derive(Default)]
struct State {
    buttons: u32,
    triggers: [u8; 2],
    sticks: [i16; 4],
}

fn state_packet(
    slot: u8,
    mut mask: u16,
    state: State,
    gen3: bool,
    gen5: bool,
    sunshine: bool,
) -> Packet {
    // Old callers could sign-extend a 16-bit button bitmask.
    let mut buttons = if state.buttons & 0x8000_0000 != 0 {
        state.buttons & 0xffff
    } else {
        state.buttons
    };
    let slot = if sunshine {
        slot % MAX_GAMEPADS
    } else {
        if buttons & MISC != 0 {
            buttons |= GUIDE;
        }
        mask &= 0xf;
        slot % 4
    };
    let channel = GAMEPAD_CHANNEL + slot;
    let (mut packet, offset) = if gen3 {
        let mut packet = Packet::with_header(SINGLE_CONTROLLER, 28, channel, RELIABLE);
        packet.bytes[8..10].copy_from_slice(&0x1400_u16.to_le_bytes());
        packet.bytes[22..26].copy_from_slice(&0x9c_u32.to_le_bytes());
        packet.bytes[26..28].copy_from_slice(&0x55_u16.to_le_bytes());
        (packet, 10)
    } else {
        let magic = if gen5 { CONTROLLER } else { CONTROLLER_LEGACY };
        let mut packet = Packet::with_header(magic, 34, channel, RELIABLE);
        packet.bytes[8..10].copy_from_slice(&0x1a_u16.to_le_bytes());
        packet.bytes[10..12].copy_from_slice(&u16::from(slot).to_le_bytes());
        packet.bytes[12..14].copy_from_slice(&mask.to_le_bytes());
        packet.bytes[14..16].copy_from_slice(&0x14_u16.to_le_bytes());
        packet.bytes[28..30].copy_from_slice(&0x9c_u16.to_le_bytes());
        if sunshine {
            packet.bytes[30..32].copy_from_slice(&((buttons >> 16) as u16).to_le_bytes());
        }
        packet.bytes[32..34].copy_from_slice(&0x55_u16.to_le_bytes());
        (packet, 16)
    };
    packet.bytes[offset..offset + 2].copy_from_slice(&(buttons as u16).to_le_bytes());
    packet.bytes[offset + 2..offset + 4].copy_from_slice(&state.triggers);
    for (bytes, axis) in packet.bytes[offset + 4..offset + 12]
        .chunks_exact_mut(2)
        .zip(state.sticks)
    {
        bytes.copy_from_slice(&axis.to_le_bytes());
    }
    packet
}

fn state_for_host(slot: u8, mask: u16, state: State) -> Packet {
    state_packet(
        slot,
        mask,
        state,
        host_supports(GEN3),
        host_supports(GEN5),
        host_supports(SUNSHINE),
    )
}

#[unsafe(export_name = "LiSendMultiControllerEvent")]
extern "C" fn controller(
    slot: i16,
    mask: i16,
    buttons: i32,
    left: u8,
    right: u8,
    lx: i16,
    ly: i16,
    rx: i16,
    ry: i16,
) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if slot < 0 {
        return INVALID;
    }
    let state = State {
        buttons: buttons as u32,
        triggers: [left, right],
        sticks: [lx, ly, rx, ry],
    };
    enqueue(state_for_host((slot % i16::from(MAX_GAMEPADS)) as u8, mask as u16, state).into())
}

#[unsafe(export_name = "LiSendControllerEvent")]
extern "C" fn single_controller(
    buttons: i32,
    left: u8,
    right: u8,
    lx: i16,
    ly: i16,
    rx: i16,
    ry: i16,
) -> i32 {
    controller(0, 1, buttons, left, right, lx, ly, rx, ry)
}

#[unsafe(export_name = "LiSendControllerArrivalEvent")]
extern "C" fn controller_arrival(
    slot: u8,
    mask: u16,
    kind: u8,
    buttons: u32,
    mut caps: u16,
) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    let slot = slot % MAX_GAMEPADS;
    let neutral = state_for_host(slot, mask, State::default());
    if !host_supports(SUNSHINE) {
        return enqueue(neutral.into());
    }
    if caps & DUAL_TOUCHPAD != 0 {
        caps |= TOUCHPAD;
    }
    let mut arrival = Packet::with_header(ARRIVAL, 16, GAMEPAD_CHANNEL + slot, RELIABLE);
    arrival.bytes[8..10].copy_from_slice(&[slot, kind]);
    arrival.bytes[10..12].copy_from_slice(&caps.to_le_bytes());
    arrival.bytes[12..16].copy_from_slice(&buttons.to_le_bytes());
    // Enqueue the arrival and fallback state together because clients retry
    // the arrival when the queue is full.
    enqueue_arrival(arrival, neutral)
}

#[unsafe(export_name = "LiSendControllerTouchEvent2")]
extern "C" fn controller_touch(
    slot: u8,
    event: u8,
    touchpad: u8,
    id: u32,
    x: f32,
    y: f32,
    pressure: f32,
) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !host_supports(CONTROLLER_SENSORS) {
        return UNSUPPORTED;
    }
    let slot = slot % MAX_GAMEPADS;
    let flags = if moving(event) { 0 } else { RELIABLE };
    let mut packet = Packet::with_header(CONTROLLER_TOUCH, 28, GAMEPAD_CHANNEL + slot, flags);
    packet.bytes[8..12].copy_from_slice(&[slot, event, 0, touchpad]);
    packet.bytes[12..16].copy_from_slice(&id.to_le_bytes());
    floats(&mut packet.bytes[16..28], [x, y, pressure]);
    enqueue(packet.into())
}

#[unsafe(export_name = "LiSendControllerTouchEvent")]
extern "C" fn first_controller_touch(
    slot: u8,
    event: u8,
    id: u32,
    x: f32,
    y: f32,
    pressure: f32,
) -> i32 {
    controller_touch(slot, event, 0, id, x, y, pressure)
}

#[unsafe(export_name = "LiSendControllerMotionEvent")]
extern "C" fn controller_motion(slot: u8, kind: u8, x: f32, y: f32, z: f32) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !(1..=2).contains(&kind) {
        return -3;
    }
    if !host_supports(CONTROLLER_SENSORS) {
        return UNSUPPORTED;
    }
    let slot = slot % MAX_GAMEPADS;
    let flags = if kind == 2 && [x, y, z] == [0.0; 3] {
        RELIABLE
    } else {
        0
    };
    let mut packet = Packet::with_header(SENSOR, 24, SENSOR_CHANNEL + slot, flags);
    packet.bytes[8..10].copy_from_slice(&[slot, kind]);
    floats(&mut packet.bytes[12..24], [x, y, z]);
    enqueue(packet.into())
}

#[unsafe(export_name = "LiSendControllerBatteryEvent")]
extern "C" fn controller_battery(slot: u8, state: u8, percentage: u8) -> i32 {
    if !beam_input_running() {
        return NOT_RUNNING;
    }
    if !host_supports(SUNSHINE) {
        return UNSUPPORTED;
    }
    let slot = slot % MAX_GAMEPADS;
    let mut packet = Packet::with_header(BATTERY, 12, GAMEPAD_CHANNEL + slot, RELIABLE);
    packet.bytes[8..11].copy_from_slice(&[slot, state, percentage]);
    enqueue(packet.into())
}

pub(super) fn haptics() -> Packet {
    let mut packet = Packet::with_header(HAPTICS, 10, 0, RELIABLE);
    packet.bytes[8..10].copy_from_slice(&1_u16.to_le_bytes());
    packet
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_wire_bytes_for_single_and_multiple_controllers() {
        let state = || State {
            buttons: MISC | 0x8000,
            triggers: [5, 9],
            sticks: [1, -2, 300, -400],
        };
        let legacy = state_packet(9, 0xffff, state(), true, false, false);
        assert_eq!(legacy.channel, 17);
        assert_eq!(
            &legacy.bytes[..28],
            &[
                0, 0, 0, 24, 10, 0, 0, 0, 0, 0x14, 0, 0x84, 5, 9, 1, 0, 0xfe, 0xff, 0x2c, 1, 0x70,
                0xfe, 0x9c, 0, 0, 0, 0x55, 0,
            ]
        );
        let gen4 = state_packet(9, 0xffff, state(), false, false, false);
        assert_eq!((gen4.magic(), gen4.len), (13, 34));
        assert_eq!(&gen4.bytes[10..14], &[1, 0, 0xf, 0]);
        let sunshine = state_packet(9, 0x200, state(), false, true, true);
        assert_eq!(sunshine.channel, 25);
        assert_eq!(
            &sunshine.bytes[..34],
            &[
                0, 0, 0, 30, 12, 0, 0, 0, 0x1a, 0, 9, 0, 0, 2, 0x14, 0, 0, 0x80, 5, 9, 1, 0, 0xfe,
                0xff, 0x2c, 1, 0x70, 0xfe, 0x9c, 0, 0x20, 0, 0x55, 0,
            ]
        );
    }

    #[test]
    fn repairs_sign_extended_button_mask() {
        let packet = state_packet(
            0,
            1,
            State {
                buttons: 0xffff_8000,
                ..State::default()
            },
            false,
            true,
            true,
        );
        assert_eq!(&packet.bytes[16..18], &[0, 0x80]);
        assert_eq!(&packet.bytes[30..32], &[0, 0]);
    }
}
