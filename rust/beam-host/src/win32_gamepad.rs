use std::time::Instant;

const DPAD: [u16; 16] = [8, 0, 4, 0, 6, 7, 5, 7, 2, 1, 3, 1, 2, 1, 3, 1];
const START: u32 = 0x0010;
const BACK: u32 = 0x0020;
const LEFT_STICK: u32 = 0x0040;
const RIGHT_STICK: u32 = 0x0080;
const LEFT_BUTTON: u32 = 0x0100;
const RIGHT_BUTTON: u32 = 0x0200;
const HOME: u32 = 0x0400;
const CROSS: u32 = 0x1000;
const CIRCLE: u32 = 0x2000;
const SQUARE: u32 = 0x4000;
const TRIANGLE: u32 = 0x8000;
const TOUCHPAD: u32 = 0x100000;
const MISC: u32 = 0x200000;
const X360_BUTTON_MASK: u32 = 0xf7ff;
const DS4_FACE_BUTTONS: [(u32, u16); 10] = [
    (SQUARE, 1 << 4),
    (CROSS, 1 << 5),
    (CIRCLE, 1 << 6),
    (TRIANGLE, 1 << 7),
    (LEFT_BUTTON, 1 << 8),
    (RIGHT_BUTTON, 1 << 9),
    (BACK, 1 << 12),
    (START, 1 << 13),
    (LEFT_STICK, 1 << 14),
    (RIGHT_STICK, 1 << 15),
];
const TOUCH_DOWN: u8 = 1;
const TOUCH_UP: u8 = 2;
const TOUCH_MOVE: u8 = 3;
const TOUCH_CANCEL: u8 = 4;
const TOUCH_CANCEL_ALL: u8 = 7;
const TRACKING_UP: u8 = 0x80;
const EARTH_G: f32 = 9.80665;
const ACCEL: u8 = 1;
const GYRO: u8 = 2;
const BATTERY_UNKNOWN: u8 = 0xff;

#[repr(C)]
pub(super) struct State {
    buttons: u32,
    left_trigger: u8,
    right_trigger: u8,
    left_x: i16,
    left_y: i16,
    right_x: i16,
    right_y: i16,
}

#[repr(C)]
pub(super) struct XboxReport {
    buttons: [u8; 2],
    triggers: [u8; 2],
    sticks: [[u8; 2]; 4],
}

impl XboxReport {
    pub(super) fn bytes(&self) -> &[u8; 12] {
        // These fields are byte aligned, with no padding.
        unsafe { &*(std::ptr::from_ref(self).cast()) }
    }
}

impl From<&State> for XboxReport {
    fn from(state: &State) -> Self {
        let guide = if state.buttons & MISC != 0 { HOME } else { 0 };
        Self {
            buttons: (((state.buttons & X360_BUTTON_MASK) | guide) as u16).to_le_bytes(),
            triggers: [state.left_trigger, state.right_trigger],
            sticks: [state.left_x, state.left_y, state.right_x, state.right_y]
                .map(i16::to_le_bytes),
        }
    }
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Finger {
    tracking: u8,
    position: [u8; 3],
}

impl Finger {
    const UP: Self = Self {
        tracking: TRACKING_UP,
        position: [0; 3],
    };
}

#[derive(Clone, Copy)]
#[repr(C)]
struct TouchReport {
    packet: u8,
    fingers: [Finger; 2],
}

impl TouchReport {
    const EMPTY: Self = Self {
        packet: 0,
        fingers: [Finger::UP; 2],
    };
}

// Byte-aligned fields match the packed ViGEm DS4_REPORT_EX USB report.
#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct Ds4Report {
    sticks: [u8; 4],
    buttons: [u8; 2],
    special: u8,
    triggers: [u8; 2],
    timestamp: [u8; 2],
    battery: u8,
    gyro: [[u8; 2]; 3],
    accel: [[u8; 2]; 3],
    reserved1: [u8; 5],
    battery_status: u8,
    reserved2: [u8; 2],
    touch_count: u8,
    touch: TouchReport,
    previous_touch: [TouchReport; 2],
    reserved3: [u8; 3],
}

impl Ds4Report {
    pub(super) fn bytes(&self) -> &[u8; 63] {
        // These fields are byte aligned, with no padding.
        unsafe { &*(std::ptr::from_ref(self).cast()) }
    }
}

const _: () = assert!(size_of::<State>() == 16);
const _: () = assert!(size_of::<XboxReport>() == 12);
const _: () = assert!(size_of::<Ds4Report>() == 63);

pub(super) struct Ds4 {
    report: Ds4Report,
    contacts: [Option<u32>; 2],
    last_report: Instant,
}

fn stick_x(raw: i16) -> u8 {
    ((i32::from(raw) + 32768) / 257) as u8
}

fn stick_y(raw: i16) -> u8 {
    let mapped = -(32766 + i32::from(raw)) / 257;
    if mapped == 0 { 0xff } else { mapped as u8 }
}

impl Ds4 {
    pub(super) fn new() -> Self {
        let mut pad = Self {
            report: Ds4Report {
                sticks: [0x80; 4],
                buttons: 8_u16.to_le_bytes(),
                special: 0,
                triggers: [0; 2],
                timestamp: [0; 2],
                battery: 0xff,
                gyro: [[0; 2]; 3],
                accel: [[0; 2]; 3],
                reserved1: [0; 5],
                battery_status: 0x1a,
                reserved2: [0; 2],
                touch_count: 1,
                touch: TouchReport::EMPTY,
                previous_touch: [TouchReport::EMPTY; 2],
                reserved3: [0; 3],
            },
            contacts: [None; 2],
            last_report: Instant::now(),
        };
        pad.motion(ACCEL, [0.0, EARTH_G, 0.0]);
        pad.motion(GYRO, [0.0; 3]);
        pad
    }

    pub(super) fn controls(&mut self, state: &State, back_as_touchpad: bool) {
        let flags = state.buttons;
        let mut buttons = DPAD[(flags & 0xf) as usize];
        for (input, output) in DS4_FACE_BUTTONS {
            if flags & input != 0 {
                buttons |= output;
            }
        }
        buttons |= u16::from(state.left_trigger != 0) << 10;
        buttons |= u16::from(state.right_trigger != 0) << 11;
        self.report.buttons = buttons.to_le_bytes();
        let press_touchpad =
            flags & (TOUCHPAD | MISC) != 0 || (back_as_touchpad && flags & BACK != 0);
        self.report.special = u8::from(flags & HOME != 0) | (u8::from(press_touchpad) << 1);
        self.report.triggers = [state.left_trigger, state.right_trigger];
        self.report.sticks = [
            stick_x(state.left_x),
            stick_y(state.left_y),
            stick_x(state.right_x),
            stick_y(state.right_y),
        ];
    }

    pub(super) fn motion(&mut self, kind: u8, axes: [f32; 3]) -> bool {
        let (target, ranges) = match kind {
            ACCEL => (
                &mut self.report.accel,
                [(-297.0, 1.010796), (-42.0, 1.014614), (-512.0, 1.024768)],
            ),
            GYRO => (
                &mut self.report.gyro,
                [(1.0, 0.977596), (0.0, 0.972370), (0.0, 0.971550)],
            ),
            _ => return false,
        };
        for ((out, axis), (bias, calibration)) in target.iter_mut().zip(axes).zip(ranges) {
            let units = if kind == ACCEL {
                axis / EARTH_G * 8192.0
            } else {
                axis * 16.0
            };
            let calibrated = ((units as i32) as f32 + bias) / calibration;
            *out = (calibrated as i16).to_le_bytes();
        }
        true
    }

    pub(super) fn battery(&mut self, state: u8, percentage: u8) {
        let status = &mut self.report.battery_status;
        match state {
            2 | 3 => {
                if state == 3 {
                    *status |= 0x10
                } else {
                    *status &= !0x10
                }
                if *status & 0x0f > 0x0a {
                    *status = (*status & !0x0f) | 5;
                }
            }
            5 => {
                *status = 0x1b;
                self.report.battery = 0xff;
            }
            1 | 4 => *status = 0x1f,
            _ => {}
        }
        if percentage != BATTERY_UNKNOWN {
            let percentage = percentage.min(100);
            self.report.battery = (u16::from(percentage) * 255 / 100) as u8;
            if *status & 0x10 != 0 && *status & 0x0f <= 0x0a {
                *status = (*status & !0x0f) | ((percentage + 5) / 10);
            }
        }
    }

    pub(super) fn touch(&mut self, event: u8, id: u32, x: f32, y: f32) -> bool {
        let touch = &mut self.report.touch;
        if event == TOUCH_CANCEL_ALL {
            self.contacts = [None; 2];
            for finger in &mut touch.fingers {
                finger.tracking |= TRACKING_UP;
            }
            touch.packet = touch.packet.wrapping_add(1);
            return true;
        }
        let existing = self.contacts.iter().position(|slot| *slot == Some(id));
        let index = match (existing, event) {
            (Some(index), TOUCH_DOWN | TOUCH_MOVE | TOUCH_UP | TOUCH_CANCEL) => index,
            (None, TOUCH_DOWN) => {
                let Some(index) = self.contacts.iter().position(Option::is_none) else {
                    return false;
                };
                self.contacts[index] = Some(id);
                let tracking = &mut touch.fingers[index].tracking;
                // The high bit is the up flag. Wrap the ID at 127, independently.
                *tracking = tracking.wrapping_add(1) & !TRACKING_UP;
                index
            }
            _ => return false,
        };
        let finger = &mut touch.fingers[index];
        if matches!(event, TOUCH_UP | TOUCH_CANCEL) {
            self.contacts[index] = None;
            finger.tracking |= TRACKING_UP;
        }
        let x = (x.clamp(0.0, 1.0) * 1920.0) as u16;
        let y = (y.clamp(0.0, 1.0) * 943.0) as u16;
        finger.position = [x as u8, ((x >> 8) | ((y & 0xf) << 4)) as u8, (y >> 4) as u8];
        touch.packet = touch.packet.wrapping_add(1);
        true
    }

    pub(super) fn frame(&mut self, now: Instant) -> &Ds4Report {
        let ticks = (now.saturating_duration_since(self.last_report).as_nanos() / 5333) as u16;
        self.report.timestamp = u16::from_le_bytes(self.report.timestamp)
            .wrapping_add(ticks)
            .to_le_bytes();
        self.last_report = now;
        &self.report
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    fn controls() -> State {
        State {
            buttons: 0x0009 | BACK | CROSS | MISC,
            left_trigger: 45,
            right_trigger: 230,
            left_x: i16::MIN,
            left_y: i16::MAX,
            right_x: 123,
            right_y: -456,
        }
    }

    #[test]
    fn encodes_xbox_report_with_guide_and_full_signed_axes() {
        let report = XboxReport::from(&controls());
        assert_eq!(u16::from_le_bytes(report.buttons), 0x1429);
        assert_eq!(report.triggers, [45, 230]);
        assert_eq!(
            report.sticks.map(i16::from_le_bytes),
            [i16::MIN, i16::MAX, 123, -456]
        );
    }

    #[test]
    fn encodes_ds4_controls_and_packed_driver_layout() {
        let mut pad = Ds4::new();
        let mut state = controls();
        state.buttons &= !MISC;
        pad.controls(&state, false);
        assert_eq!(u16::from_le_bytes(pad.report.buttons), 0x1c21);
        assert_eq!(pad.report.special, 0);
        assert_eq!(pad.report.sticks, [0, 2, 127, 131]);
        pad.controls(&state, true);
        assert_eq!(pad.report.special, 2);
        assert_eq!(std::mem::offset_of!(Ds4Report, timestamp), 9);
        assert_eq!(std::mem::offset_of!(Ds4Report, battery_status), 29);
        assert_eq!(std::mem::offset_of!(Ds4Report, touch), 33);
    }

    #[test]
    fn preserves_sensor_calibration_and_battery_without_overwriting_special_status() {
        let mut pad = Ds4::new();
        assert_eq!(pad.report.accel.map(i16::from_le_bytes), [-293, 8032, -499]);
        assert!(pad.motion(GYRO, [10.0, -10.0, 1.0]));
        assert_eq!(pad.report.gyro.map(i16::from_le_bytes), [164, -164, 16]);
        assert!(!pad.motion(0, [0.0; 3]));
        pad.battery(3, 67);
        assert_eq!((pad.report.battery, pad.report.battery_status), (170, 0x17));
        pad.battery(5, BATTERY_UNKNOWN);
        assert_eq!((pad.report.battery, pad.report.battery_status), (255, 0x1b));
    }

    #[test]
    fn recycles_ds4_finger_ids_and_keeps_ticks_through_wraparound() {
        let mut pad = Ds4::new();
        for cycle in 1..=130_u8 {
            assert!(pad.touch(TOUCH_DOWN, 18, 0.5, 0.5));
            assert_eq!(pad.report.touch.fingers[0].tracking, cycle & 0x7f);
            assert!(pad.touch(TOUCH_DOWN, 18, 0.5, 0.5));
            assert_eq!(pad.contacts, [Some(18), None]);
            assert!(pad.touch(TOUCH_UP, 18, 0.5, 0.5));
            assert_ne!(pad.report.touch.fingers[0].tracking & TRACKING_UP, 0);
        }
        assert!(pad.touch(TOUCH_DOWN, 18, 0.5, 0.5));
        assert!(pad.touch(TOUCH_DOWN, 19, 1.0, 1.0));
        assert!(!pad.touch(TOUCH_DOWN, 20, 0.0, 0.0));
        assert_eq!(pad.report.touch.fingers[0].position, [0xc0, 0x73, 0x1d]);
        assert!(pad.touch(TOUCH_CANCEL_ALL, 0, 0.0, 0.0));
        assert_eq!(pad.contacts, [None, None]);
        pad.report.timestamp = (u16::MAX - 1).to_le_bytes();
        let next = pad.last_report + Duration::from_nanos(5333 * 5);
        assert_eq!(u16::from_le_bytes(pad.frame(next).timestamp), 3);
    }
}
