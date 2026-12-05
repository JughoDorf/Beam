const BACK: u32 = 0x0020;
const HOME: u32 = 0x0400;
const SUPPRESS_BACK: u32 = 1;
const PULSE_HOME: u32 = 2;

#[derive(Debug, PartialEq, Eq)]
#[repr(u32)]
enum Hold {
    Keep,
    Start,
    Cancel,
}

#[repr(C)]
struct Update {
    buttons: u32,
    hold: Hold,
}

#[derive(Default)]
#[repr(C)]
struct Gesture {
    physical_buttons: u32,
    flags: u32,
}

impl Gesture {
    fn buttons(&self) -> u32 {
        let mut buttons = self.physical_buttons;
        if self.flags & SUPPRESS_BACK != 0 {
            buttons &= !BACK;
        }
        if self.flags & PULSE_HOME != 0 {
            buttons |= HOME;
        }
        buttons
    }

    fn update(&mut self, buttons: u32) -> Update {
        let was_pressed = self.physical_buttons & BACK != 0;
        let pressed = buttons & BACK != 0;
        self.physical_buttons = buttons;
        if !pressed {
            self.flags &= !SUPPRESS_BACK;
        }
        let hold = match (was_pressed, pressed) {
            (false, true) => Hold::Start,
            (true, false) => Hold::Cancel,
            _ => Hold::Keep,
        };
        Update {
            buttons: self.buttons(),
            hold,
        }
    }

    fn begin_pulse(&mut self) -> Option<[u32; 2]> {
        if self.physical_buttons & BACK == 0 || self.flags & SUPPRESS_BACK != 0 {
            return None;
        }
        self.flags |= SUPPRESS_BACK;
        let back_released = self.buttons();
        self.flags |= PULSE_HOME;
        Some([back_released, self.buttons()])
    }

    fn end_pulse(&mut self) -> u32 {
        self.flags &= !PULSE_HOME;
        self.buttons()
    }
}

// The input worker owns the state and supplies the timer events in order.
#[unsafe(no_mangle)]
extern "C" fn beam_gamepad_home_update(state: &mut Gesture, buttons: u32) -> Update {
    state.update(buttons)
}

#[unsafe(no_mangle)]
extern "C" fn beam_gamepad_home_begin(state: &mut Gesture, reports: &mut [u32; 2]) -> bool {
    let Some(buttons) = state.begin_pulse() else {
        return false;
    };
    *reports = buttons;
    true
}

#[unsafe(no_mangle)]
extern "C" fn beam_gamepad_home_end(state: &mut Gesture) -> u32 {
    state.end_pulse()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_tap_releases_back_and_disarms_hold() {
        let mut state = Gesture::default();
        assert_eq!(state.update(BACK).hold, Hold::Start);
        assert_eq!(state.update(BACK).hold, Hold::Keep);
        let released = state.update(0);
        assert_eq!(released.hold, Hold::Cancel);
        assert_eq!(released.buttons, 0);
        assert_eq!(state.begin_pulse(), None);
    }

    #[test]
    fn pulse_keeps_new_buttons_and_suppresses_only_the_old_back_hold() {
        const CROSS: u32 = 0x1000;
        let mut state = Gesture::default();
        assert_eq!(state.update(BACK).buttons, BACK);
        assert_eq!(state.begin_pulse(), Some([0, HOME]));
        assert_eq!(state.update(BACK | CROSS).buttons, HOME | CROSS);
        assert_eq!(state.begin_pulse(), None);
        assert_eq!(state.update(CROSS).buttons, HOME | CROSS);
        assert_eq!(state.update(BACK | CROSS).hold, Hold::Start);
        assert_eq!(state.end_pulse(), BACK | CROSS);
        assert_eq!(state.begin_pulse(), Some([CROSS, HOME | CROSS]));
        assert_eq!(state.end_pulse(), CROSS);
    }

    #[test]
    fn ending_emulation_preserves_a_physically_pressed_home_button() {
        let mut state = Gesture::default();
        state.update(BACK);
        assert_eq!(state.begin_pulse(), Some([0, HOME]));
        assert_eq!(state.update(BACK | HOME).buttons, HOME);
        assert_eq!(state.end_pulse(), HOME);
        assert_eq!(state.update(BACK).buttons, 0);
    }
}
