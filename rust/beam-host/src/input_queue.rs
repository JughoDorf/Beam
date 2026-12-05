use std::{collections::VecDeque, ptr, slice, sync::Mutex, time::Instant};

use beam_netcore::latency::Histogram;

const HEADER_SIZE: usize = 8;
pub(crate) const MAX_TEXT_BYTES: usize = 32;
const MAX_PACKET_SIZE: usize = HEADER_SIZE + MAX_TEXT_BYTES;
const MAX_PENDING: usize = 128;
const MOTION_LIMIT: usize = MAX_PENDING - 32;
const CONTROLLER: u32 = 1 << 8;
const TOUCH: u32 = 1 << 9;
const PEN: u32 = 1 << 10;
const MOUSE: u32 = 1 << 11;
const KEYBOARD: u32 = 1 << 12;

const KEY_DOWN: u32 = 0x03;
const KEY_UP: u32 = 0x04;
const MOUSE_ABSOLUTE: u32 = 0x05;
const MOUSE_RELATIVE: u32 = 0x07;
const MOUSE_DOWN: u32 = 0x08;
const MOUSE_UP: u32 = 0x09;
const SCROLL_VERTICAL: u32 = 0x0a;
const CONTROLLER_STATE: u32 = 0x0c;
const UTF8_TEXT: u32 = 0x17;
const SCROLL_HORIZONTAL: u32 = 0x55000001;
const TOUCH_EVENT: u32 = 0x55000002;
const PEN_EVENT: u32 = 0x55000003;
const CONTROLLER_ARRIVAL: u32 = 0x55000004;
const CONTROLLER_TOUCH: u32 = 0x55000005;
const CONTROLLER_MOTION: u32 = 0x55000006;
const CONTROLLER_BATTERY: u32 = 0x55000007;

struct Packet {
    magic: u32,
    permission: u32,
    len: usize,
    bytes: [u8; MAX_PACKET_SIZE],
    received_at: Instant,
}

impl Packet {
    fn parse(data: &[u8], permission: u32) -> Option<Self> {
        // Input.h defines a big-endian length and a little-endian type.
        let (length, body) = data.split_first_chunk::<4>()?;
        let (magic, _) = body.split_first_chunk::<4>()?;
        if u32::from_be_bytes(*length) as usize != body.len() {
            return None;
        }
        let magic = u32::from_le_bytes(*magic);
        let (required, packet_size) = match magic {
            KEY_DOWN | KEY_UP => (KEYBOARD, 14),
            UTF8_TEXT if data.len() <= MAX_PACKET_SIZE => (KEYBOARD, data.len()),
            MOUSE_ABSOLUTE => (MOUSE, 18),
            MOUSE_RELATIVE => (MOUSE, 12),
            MOUSE_DOWN | MOUSE_UP => (MOUSE, 9),
            SCROLL_VERTICAL => (MOUSE, 14),
            SCROLL_HORIZONTAL => (MOUSE, 10),
            CONTROLLER_STATE => (CONTROLLER, 34),
            TOUCH_EVENT => (TOUCH, 36),
            PEN_EVENT => (PEN, 36),
            CONTROLLER_ARRIVAL => (CONTROLLER, 16),
            CONTROLLER_TOUCH => (CONTROLLER, 28),
            CONTROLLER_MOTION => (CONTROLLER, 24),
            CONTROLLER_BATTERY => (CONTROLLER, 12),
            _ => return None,
        };
        if packet_size != data.len() || permission & required == 0 {
            return None;
        }
        let mut bytes = [0; MAX_PACKET_SIZE];
        bytes[..data.len()].copy_from_slice(data);
        Some(Self {
            magic,
            permission: required,
            len: data.len(),
            bytes,
            received_at: Instant::now(),
        })
    }

    fn combine(&mut self, next: &Self) -> bool {
        if self.magic != next.magic {
            return false;
        }
        let a = &mut self.bytes;
        let b = &next.bytes;
        match self.magic {
            MOUSE_RELATIVE => {
                let Some(dx) = sum_delta(a, b, 8) else {
                    return false;
                };
                let Some(dy) = sum_delta(a, b, 10) else {
                    return false;
                };
                a[8..10].copy_from_slice(&dx);
                a[10..12].copy_from_slice(&dy);
                true
            }
            SCROLL_VERTICAL | SCROLL_HORIZONTAL => {
                let Some(delta) = sum_delta(a, b, 8) else {
                    return false;
                };
                a[8..10].copy_from_slice(&delta);
                if self.magic == SCROLL_VERTICAL {
                    a[10..12].copy_from_slice(&delta);
                }
                true
            }
            _ => {
                let replace = match self.magic {
                    MOUSE_ABSOLUTE => a[14..18] == b[14..18],
                    CONTROLLER_STATE => {
                        // Controller number, active mask and both button flag fields.
                        a[10..14] == b[10..14] && a[16..18] == b[16..18] && a[30..32] == b[30..32]
                    }
                    TOUCH_EVENT => moving(a[8]) && a[8] == b[8] && a[12..16] == b[12..16],
                    PEN_EVENT => moving(a[8]) && a[8..11] == b[8..11],
                    CONTROLLER_TOUCH => {
                        moving(a[9]) && a[8..10] == b[8..10] && a[12..16] == b[12..16]
                    }
                    CONTROLLER_MOTION => a[8..10] == b[8..10],
                    _ => false,
                };
                if replace {
                    *a = *b;
                }
                replace
            }
        }
    }
}

fn moving(event: u8) -> bool {
    matches!(event, 0x00 | 0x03) // LI_TOUCH_EVENT_HOVER or LI_TOUCH_EVENT_MOVE
}

fn sum_delta(left: &[u8], right: &[u8], at: usize) -> Option<[u8; 2]> {
    let lhs = i16::from_be_bytes([left[at], left[at + 1]]);
    let rhs = i16::from_be_bytes([right[at], right[at + 1]]);
    lhs.checked_add(rhs).map(i16::to_be_bytes)
}

#[derive(Default)]
struct Pending {
    entries: VecDeque<Packet>,
    scheduled: bool,
    closed: bool,
    delay: Histogram,
}

#[derive(Default)]
struct Queue(Mutex<Pending>);

impl Queue {
    // 1 schedules the sole drain task, 0 leaves it alone, -1 ends the
    // session so server cleanup releases previously injected buttons.
    fn push(&self, packet: Packet) -> i32 {
        let Ok(mut state) = self.0.lock() else {
            return -1;
        };
        if state.closed {
            return -1;
        }
        let motion = |packet: &Packet| matches!(packet.magic, MOUSE_ABSOLUTE | MOUSE_RELATIVE);
        if state
            .entries
            .back_mut()
            .is_some_and(|last| last.combine(&packet))
        {
            return 0;
        }
        if state.entries.len() >= MOTION_LIMIT && motion(&packet) {
            return 0;
        }
        if state.entries.len() == MAX_PENDING {
            if let Some(index) = state.entries.iter().position(motion) {
                state.entries.remove(index);
            } else {
                state.closed = true;
                state.entries.clear();
                return -1;
            }
        }
        state.entries.push_back(packet);
        i32::from(!std::mem::replace(&mut state.scheduled, true))
    }

    fn pop(&self) -> Option<Packet> {
        let mut state = self.0.lock().ok()?;
        let packet = state.entries.pop_front();
        if let Some(packet) = &packet {
            state
                .delay
                .record(packet.received_at.elapsed().as_micros() as u64);
        }
        if packet.is_none() {
            state.scheduled = false;
        }
        packet
    }

    fn reset_controllers(&self) {
        if let Ok(mut state) = self.0.lock() {
            state
                .entries
                .retain(|packet| packet.permission != CONTROLLER);
        }
    }

    fn close(&self) {
        if let Ok(mut state) = self.0.lock() {
            state.closed = true;
            state.entries.clear();
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_input_queue_close(queue: &Queue) {
    queue.close();
}

#[unsafe(no_mangle)]
extern "C" fn beam_input_queue_delay(queue: &Queue, samples: &mut u64, capped: &mut bool) -> u32 {
    let Some(p95) = queue.0.lock().unwrap().delay.p95() else {
        *samples = 0;
        *capped = false;
        return 0;
    };
    *samples = p95.samples;
    *capped = p95.capped;
    u32::from(p95.ms)
}
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_input_queue_create() -> *mut Queue {
    Box::into_raw(Box::new(Queue::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_input_queue_free(queue: *mut Queue) {
    if !queue.is_null() {
        drop(unsafe { Box::from_raw(queue) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_input_queue_push(
    queue: *const Queue,
    data: *const u8,
    length: usize,
    permission: u32,
) -> i32 {
    let Some(queue) = (unsafe { queue.as_ref() }) else {
        return -1;
    };
    if data.is_null() || !(HEADER_SIZE..=MAX_PACKET_SIZE).contains(&length) {
        return 0;
    }
    let data = unsafe { slice::from_raw_parts(data, length) };
    Packet::parse(data, permission).map_or(0, |packet| queue.push(packet))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_input_queue_pop(queue: *const Queue, data: *mut u8, size: usize) -> bool {
    let Some(queue) = (unsafe { queue.as_ref() }) else {
        return false;
    };
    if data.is_null() || size < MAX_PACKET_SIZE {
        return false;
    }
    let Some(packet) = queue.pop() else {
        return false;
    };
    unsafe { ptr::copy_nonoverlapping(packet.bytes.as_ptr(), data, packet.len) };
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_input_queue_reset_controllers(queue: *const Queue) {
    if let Some(queue) = unsafe { queue.as_ref() } {
        queue.reset_controllers();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wire(magic: u32, payload_size: usize) -> Vec<u8> {
        let mut wire = (payload_size as u32 + 4).to_be_bytes().to_vec();
        wire.extend(magic.to_le_bytes());
        wire.resize(HEADER_SIZE + payload_size, 0);
        wire
    }

    #[test]
    fn validates_packet_size_and_separate_device_permissions() {
        for (magic, payload, permission) in [
            (MOUSE_RELATIVE, 4, MOUSE),
            (MOUSE_ABSOLUTE, 10, MOUSE),
            (KEY_DOWN, 6, KEYBOARD),
            (UTF8_TEXT, 1, KEYBOARD),
            (CONTROLLER_STATE, 26, CONTROLLER),
            (CONTROLLER_TOUCH, 20, CONTROLLER),
            (CONTROLLER_MOTION, 16, CONTROLLER),
            (TOUCH_EVENT, 28, TOUCH),
            (PEN_EVENT, 28, PEN),
        ] {
            assert!(Packet::parse(&wire(magic, payload), permission).is_some());
            assert!(Packet::parse(&wire(magic, payload), !permission).is_none());
            if magic != UTF8_TEXT {
                assert!(Packet::parse(&wire(magic, payload - 1), permission).is_none());
            }
        }
        let mut truncated = wire(KEY_UP, 6);
        truncated.pop();
        assert!(Packet::parse(&truncated, KEYBOARD).is_none());
        assert!(Packet::parse(&wire(UTF8_TEXT, 33), KEYBOARD).is_none());
    }

    #[test]
    fn adds_relative_moves_without_crossing_clicks_or_wrapping() {
        fn move_by(x: i16, y: i16) -> Packet {
            let mut wire = wire(MOUSE_RELATIVE, 4);
            wire[8..10].copy_from_slice(&x.to_be_bytes());
            wire[10..12].copy_from_slice(&y.to_be_bytes());
            Packet::parse(&wire, MOUSE).unwrap()
        }

        let queue = Queue::default();
        assert_eq!(queue.push(move_by(30, -10)), 1);
        assert_eq!(queue.push(move_by(2, 14)), 0);
        assert_eq!(queue.push(move_by(0, i16::MAX)), 0);
        assert_eq!(
            queue.push(Packet::parse(&wire(MOUSE_DOWN, 1), MOUSE).unwrap()),
            0
        );
        assert_eq!(queue.push(move_by(2, -1)), 0);
        assert_eq!(queue.pop().unwrap().bytes[8..12], [0, 32, 0, 4]);
        assert_eq!(queue.pop().unwrap().bytes[8..12], [0, 0, 0x7f, 0xff]);
        assert_eq!(queue.pop().unwrap().magic, MOUSE_DOWN);
        assert_eq!(queue.pop().unwrap().magic, MOUSE_RELATIVE);
        assert!(queue.pop().is_none());
    }

    #[test]
    fn keeps_controller_buttons_and_preserves_keyboard_on_reset() {
        fn controller(buttons: u8, stick: u8) -> Packet {
            let mut wire = wire(CONTROLLER_STATE, 26);
            wire[30] = buttons;
            wire[20] = stick;
            Packet::parse(&wire, CONTROLLER).unwrap()
        }

        let queue = Queue::default();
        assert_eq!(queue.push(controller(0, 0)), 1);
        assert_eq!(queue.push(controller(0, 12)), 0);
        assert_eq!(queue.push(controller(1, 5)), 0);
        assert_eq!(queue.pop().unwrap().bytes[20], 12);
        assert_eq!(
            queue.push(Packet::parse(&wire(KEY_DOWN, 6), KEYBOARD).unwrap()),
            0
        );
        queue.reset_controllers();
        assert_eq!(queue.pop().unwrap().magic, KEY_DOWN);
        assert!(queue.pop().is_none());
    }

    #[test]
    fn reliable_overflow_closes_input_and_discards_the_pending_batch() {
        let queue = Queue::default();
        let key = |magic| Packet::parse(&wire(magic, 6), KEYBOARD).unwrap();
        for i in 0..MAX_PENDING {
            assert_eq!(queue.push(key(KEY_DOWN)), i32::from(i == 0));
        }
        assert_eq!(queue.push(key(KEY_UP)), -1);
        assert!(queue.pop().is_none());
        assert_eq!(queue.push(key(KEY_UP)), -1);
    }
}
