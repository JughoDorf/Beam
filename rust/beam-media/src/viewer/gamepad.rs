use std::{
    ffi::c_void,
    sync::{
        Mutex,
        atomic::{AtomicBool, Ordering},
    },
};

const MAX_PADS: usize = 16;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(super) struct Snapshot {
    id: u32,
    kind: u32,
    supported: u32,
    buttons: u32,
    axes: [i16; 6],
    caps: u16,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct State {
    buttons: u32,
    sticks: [i16; 4],
    triggers: [u8; 2],
}

#[derive(Clone, Copy)]
struct Slot {
    id: u32,
    state: Option<State>,
}

#[derive(Debug, PartialEq, Eq)]
enum Packet {
    Arrival(u8, u16, u8, u32, u16),
    State(u8, u16, State),
}

unsafe extern "C" {
    fn beam_window_gamepads(
        window: *const c_void,
        snapshots: *mut Snapshot,
        capacity: usize,
    ) -> usize;
    fn beam_window_gamepad_feedback(window: *const c_void, id: u32, kind: i32, data: &[u16; 3]);
    fn LiSendControllerArrivalEvent(slot: u8, mask: u16, kind: u8, buttons: u32, caps: u16) -> i32;
    fn LiSendMultiControllerEvent(
        slot: i16,
        mask: i16,
        buttons: i32,
        left: u8,
        right: u8,
        lx: i16,
        ly: i16,
        rx: i16,
        ry: i16,
    ) -> i32;
}

impl Packet {
    fn send(self) -> bool {
        crate::transport::send(true, || unsafe {
            match self {
                Self::Arrival(slot, mask, kind, buttons, caps) => {
                    LiSendControllerArrivalEvent(slot, mask, kind, buttons, caps)
                }
                Self::State(slot, mask, state) => {
                    let [lx, ly, rx, ry] = state.sticks;
                    let [left, right] = state.triggers;
                    LiSendMultiControllerEvent(
                        i16::from(slot),
                        mask as i16,
                        state.buttons as i32,
                        left,
                        right,
                        lx,
                        ly,
                        rx,
                        ry,
                    )
                }
            }
        })
    }
}

type PadFeedback = [Option<[u16; 3]>; 3];
static FEEDBACK: Mutex<[PadFeedback; MAX_PADS]> = Mutex::new([[None; 3]; MAX_PADS]);
static FEEDBACK_PENDING: AtomicBool = AtomicBool::new(false);

pub(crate) fn reset_feedback() {
    let mut pending = FEEDBACK
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    pending.fill([None; 3]);
    FEEDBACK_PENDING.store(false, Ordering::Release);
}

fn set_feedback(slot: u16, kind: usize, value: [u16; 3]) {
    if let Some(slot) = FEEDBACK
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .get_mut(usize::from(slot))
    {
        slot[kind] = Some(value);
        FEEDBACK_PENDING.store(true, Ordering::Release);
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_viewer_rumble(slot: u16, low: u16, high: u16) {
    set_feedback(slot, 0, [low, high, 0]);
}

#[unsafe(no_mangle)]
extern "C" fn beam_viewer_trigger_rumble(slot: u16, left: u16, right: u16) {
    set_feedback(slot, 1, [left, right, 0]);
}

#[unsafe(no_mangle)]
extern "C" fn beam_viewer_controller_led(slot: u16, r: u8, g: u8, b: u8) {
    set_feedback(slot, 2, [r.into(), g.into(), b.into()]);
}

#[derive(Default)]
pub(super) struct Gamepads {
    slots: [Option<Slot>; MAX_PADS],
}

impl Gamepads {
    pub fn poll(&mut self, window: *const c_void, focused: bool) -> bool {
        let mut snapshots = [Snapshot::default(); MAX_PADS];
        let len = unsafe { beam_window_gamepads(window, snapshots.as_mut_ptr(), snapshots.len()) };
        self.sync(&snapshots[..len.min(MAX_PADS)], focused, Packet::send)
    }

    pub fn release(&mut self) {
        self.sync(&[], false, Packet::send);
    }

    pub fn apply_feedback(&self, window: *const c_void) {
        if !FEEDBACK_PENDING.load(Ordering::Acquire) {
            return;
        }
        let feedback = {
            let mut pending = FEEDBACK
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            FEEDBACK_PENDING.store(false, Ordering::Release);
            std::mem::replace(&mut *pending, [[None; 3]; MAX_PADS])
        };
        self.deliver_feedback(feedback, |id, kind, data| unsafe {
            beam_window_gamepad_feedback(window, id, kind as i32, data);
        });
    }

    fn deliver_feedback(
        &self,
        feedback: [PadFeedback; MAX_PADS],
        mut apply: impl FnMut(u32, usize, &[u16; 3]),
    ) {
        for (slot, events) in self.slots.iter().zip(feedback) {
            if let Some(slot) = slot {
                for (kind, event) in events.iter().enumerate() {
                    if let Some(value) = event {
                        apply(slot.id, kind, value);
                    }
                }
            }
        }
    }

    fn sync(
        &mut self,
        snapshots: &[Snapshot],
        focused: bool,
        mut send: impl FnMut(Packet) -> bool,
    ) -> bool {
        let mut mask = 0_u16;
        for (i, slot) in self.slots.iter().enumerate() {
            if slot.is_some() {
                mask |= 1 << i;
            }
        }
        let mut complete = true;
        for (i, slot) in self.slots.iter_mut().enumerate() {
            if slot.is_some_and(|slot| !snapshots.iter().any(|raw| raw.id == slot.id)) {
                let removed = mask & !(1 << i);
                if send(Packet::State(i as u8, removed, State::default())) {
                    mask = removed;
                    *slot = None;
                    FEEDBACK
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)[i] = [None; 3];
                } else {
                    complete = false;
                }
            }
        }
        for raw in snapshots {
            let existing = self
                .slots
                .iter()
                .position(|slot| slot.is_some_and(|slot| slot.id == raw.id));
            let index = match existing {
                Some(index) => index,
                None => {
                    let Some(index) = self.slots.iter().position(Option::is_none) else {
                        break;
                    };
                    let connected = mask | (1 << index);
                    if !send(Packet::Arrival(
                        index as u8,
                        connected,
                        controller_type(raw.kind),
                        buttons(raw.supported),
                        0x01 | raw.caps,
                    )) {
                        complete = false;
                        continue;
                    }
                    mask = connected;
                    self.slots[index] = Some(Slot {
                        id: raw.id,
                        state: None,
                    });
                    index
                }
            };
            let state = if focused {
                State::from(*raw)
            } else {
                State::default()
            };
            let Some(slot) = self.slots[index].as_mut() else {
                complete = false;
                continue;
            };
            if slot.state != Some(state) {
                if send(Packet::State(index as u8, mask, state)) {
                    slot.state = Some(state);
                } else {
                    complete = false;
                }
            }
        }
        complete
    }
}

impl From<Snapshot> for State {
    fn from(raw: Snapshot) -> Self {
        let trigger = |axis: i16| ((i32::from(axis.max(0)) * 255 + 16_383) / 32_767) as u8;
        Self {
            buttons: buttons(raw.buttons),
            sticks: [
                raw.axes[0],
                raw.axes[1].saturating_neg(),
                raw.axes[2],
                raw.axes[3].saturating_neg(),
            ],
            triggers: [trigger(raw.axes[4]), trigger(raw.axes[5])],
        }
    }
}

fn controller_type(kind: u32) -> u8 {
    match kind {
        2 | 3 => 1,  // Xbox
        4..=6 => 2,  // PlayStation
        7..=12 => 3, // Nintendo
        _ => 0,
    }
}

fn buttons(mask: u32) -> u32 {
    // SDL3 buttons in enum order, mapped to the existing GameStream flags.
    const FLAGS: [u32; 21] = [
        0x1000, 0x2000, 0x4000, 0x8000, // A B X Y
        0x20, 0x400, 0x10, 0x40, 0x80, // Back Guide Start LS RS
        0x100, 0x200, 1, 2, 4, 8, // Shoulders and D-pad
        0x200000, 0x10000, 0x20000, 0x40000, 0x80000, 0x100000, // Extended buttons
    ];
    FLAGS
        .iter()
        .enumerate()
        .filter_map(|(index, flag)| (mask & (1 << index) != 0).then_some(flag))
        .fold(0, |out, flag| out | flag)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn assigns_slots_and_sends_neutral_on_focus_loss_and_removal() {
        let mut gamepads = Gamepads::default();
        let mut packets = Vec::new();
        let mut send = |packet| {
            packets.push(packet);
            true
        };
        let pad = Snapshot {
            id: 4,
            kind: 3,
            buttons: 1,
            supported: 1,
            axes: [4, i16::MIN, 30, 42, i16::MAX, 0],
            caps: 2,
        };
        assert!(gamepads.sync(&[pad], true, &mut send));
        assert!(gamepads.sync(&[pad], false, &mut send));
        assert!(gamepads.sync(&[], false, &mut send));
        assert_eq!(
            packets,
            [
                Packet::Arrival(0, 1, 1, 0x1000, 3),
                Packet::State(
                    0,
                    1,
                    State {
                        buttons: 0x1000,
                        sticks: [4, i16::MAX, 30, -42],
                        triggers: [255, 0]
                    }
                ),
                Packet::State(0, 1, State::default()),
                Packet::State(0, 0, State::default()),
            ]
        );
    }

    #[test]
    fn retries_arrival_until_media_transport_is_ready() {
        let mut gamepads = Gamepads::default();
        let pad = Snapshot {
            id: 7,
            ..Snapshot::default()
        };
        assert!(!gamepads.sync(&[pad], true, |_| false));
        let mut packets = Vec::new();
        assert!(gamepads.sync(&[pad], true, |packet| {
            packets.push(packet);
            true
        }));
        assert_eq!(
            packets,
            [
                Packet::Arrival(0, 1, 0, 0, 1),
                Packet::State(0, 1, State::default())
            ]
        );
    }

    #[test]
    fn feedback_resolves_existing_slots_to_local_device_ids() {
        let mut gamepads = Gamepads::default();
        gamepads.slots[2] = Some(Slot {
            id: 29,
            state: None,
        });
        let mut feedback = [[None; 3]; MAX_PADS];
        feedback[2][0] = Some([500, 200, 0]);
        feedback[2][2] = Some([10, 20, 30]);
        feedback[3][1] = Some([30, 60, 0]);
        let mut applied = Vec::new();
        gamepads.deliver_feedback(feedback, |id, kind, data| applied.push((id, kind, *data)));
        assert_eq!(applied, [(29, 0, [500, 200, 0]), (29, 2, [10, 20, 30])]);
    }
}
