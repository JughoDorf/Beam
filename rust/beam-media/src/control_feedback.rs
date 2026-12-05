use std::{
    collections::VecDeque,
    slice,
    sync::{Condvar, Mutex},
    thread::{self, JoinHandle},
};

const CAPACITY: usize = 30;
const TRIGGER_EFFECT: usize = 10;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Event {
    Rumble(u16, u16, u16),
    TriggerRumble(u16, u16, u16),
    Motion(u16, u8, u16),
    Led(u16, u8, u8, u8),
    Adaptive(u16, [u8; 3], [u8; TRIGGER_EFFECT], [u8; TRIGGER_EFFECT]),
    Hdr(bool),
}

impl Event {
    fn parse(index: i32, bytes: &[u8]) -> Option<Self> {
        let word = |offset| {
            Some(u16::from_le_bytes(
                bytes.get(offset..offset + 2)?.try_into().ok()?,
            ))
        };
        Some(match index {
            6 => Self::Rumble(word(4)?, word(6)?, word(8)?),
            8 => Self::Hdr(*bytes.first()? != 0),
            9 => Self::TriggerRumble(word(0)?, word(2)?, word(4)?),
            10 => Self::Motion(word(0)?, *bytes.get(4)?, word(2)?),
            11 => Self::Led(word(0)?, *bytes.get(2)?, *bytes.get(3)?, *bytes.get(4)?),
            12 => Self::Adaptive(
                word(0)?,
                bytes.get(2..5)?.try_into().ok()?,
                bytes.get(5..5 + TRIGGER_EFFECT)?.try_into().ok()?,
                bytes
                    .get(5 + TRIGGER_EFFECT..5 + 2 * TRIGGER_EFFECT)?
                    .try_into()
                    .ok()?,
            ),
            _ => return None,
        })
    }

    fn supersedes(self, previous: Self) -> bool {
        match (previous, self) {
            (Self::Rumble(slot, ..), Self::Rumble(other, ..))
            | (Self::TriggerRumble(slot, ..), Self::TriggerRumble(other, ..))
            | (Self::Led(slot, ..), Self::Led(other, ..)) => slot == other,
            (Self::Hdr(_), Self::Hdr(_)) => true,
            _ => false,
        }
    }
}

#[repr(C)]
struct Callbacks {
    rumble: unsafe extern "C" fn(u16, u16, u16),
    triggers: unsafe extern "C" fn(u16, u16, u16),
    motion: unsafe extern "C" fn(u16, u8, u16),
    led: unsafe extern "C" fn(u16, u8, u8, u8),
    adaptive: unsafe extern "C" fn(u16, u8, u8, u8, *mut u8, *mut u8),
    hdr: unsafe extern "C" fn(bool),
}

impl Callbacks {
    fn dispatch(&self, event: Event) {
        // CallbackFixup initializes every slot. The worker has joined before
        // connection cleanup, so the callback targets still belong to this session.
        unsafe {
            match event {
                Event::Rumble(slot, low, high) => (self.rumble)(slot, low, high),
                Event::TriggerRumble(slot, left, right) => (self.triggers)(slot, left, right),
                Event::Motion(slot, kind, rate) => (self.motion)(slot, kind, rate),
                Event::Led(slot, r, g, b) => (self.led)(slot, r, g, b),
                Event::Adaptive(slot, [flags, left, right], mut l, mut r) => {
                    (self.adaptive)(slot, flags, left, right, l.as_mut_ptr(), r.as_mut_ptr());
                }
                Event::Hdr(enabled) => (self.hdr)(enabled),
            }
        }
    }
}

unsafe extern "C" {
    fn beam_feedback_callbacks() -> Callbacks;
}

struct Pending {
    events: VecDeque<Event>,
    accepting: bool,
}

impl Pending {
    fn push(&mut self, event: Event) {
        if !self.accepting {
            return;
        }
        if let Some(last) = self.events.back_mut()
            && event.supersedes(*last)
        {
            *last = event;
        } else if self.events.len() < CAPACITY {
            self.events.push_back(event);
        }
    }
}

static QUEUE: Mutex<Pending> = Mutex::new(Pending {
    events: VecDeque::new(),
    accepting: false,
});
static READY: Condvar = Condvar::new();
static WORKER: Mutex<Option<JoinHandle<()>>> = Mutex::new(None);

fn take() -> Option<Event> {
    READY
        .wait_while(
            QUEUE
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner),
            |queue| queue.accepting && queue.events.is_empty(),
        )
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .events
        .pop_front()
}

pub(super) fn start() -> i32 {
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let mut queue = QUEUE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if worker.is_some() {
        return -1;
    }
    if queue.events.capacity() < CAPACITY {
        queue.events.reserve(CAPACITY);
    }
    #[cfg(feature = "windows-viewer")]
    crate::viewer::gamepad::reset_feedback();
    let callbacks = unsafe { beam_feedback_callbacks() };
    match thread::Builder::new()
        .name("BeamControlFeedback".into())
        .spawn(move || {
            while let Some(event) = take() {
                callbacks.dispatch(event);
            }
        }) {
        Ok(thread) => {
            queue.accepting = true;
            *worker = Some(thread);
            0
        }
        Err(error) => error.raw_os_error().unwrap_or(-1),
    }
}

pub(super) fn stop(drain: bool) {
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let mut queue = QUEUE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    queue.accepting = false;
    if !drain {
        queue.events.clear();
    }
    READY.notify_one();
    drop(queue);
    if let Some(worker) = worker.take() {
        let _ = worker.join();
    }
}

/// The payload remains readable for the duration of this call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_feedback_enqueue(index: i32, payload: *const u8, length: usize) {
    if payload.is_null() || length == 0 {
        return;
    }
    let bytes = unsafe { slice::from_raw_parts(payload, length) };
    enqueue(index, bytes);
}

pub(super) fn enqueue(index: i32, bytes: &[u8]) {
    if let Some(event) = Event::parse(index, bytes) {
        QUEUE
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .push(event);
        READY.notify_one();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decodes_rumble_led_and_both_adaptive_payloads() {
        assert_eq!(
            Event::parse(6, &[0, 0, 0, 0, 2, 0, 0x57, 0x13, 0x68, 0x24]),
            Some(Event::Rumble(2, 0x1357, 0x2468))
        );
        assert_eq!(
            Event::parse(11, &[3, 0, 28, 52, 76]),
            Some(Event::Led(3, 28, 52, 76))
        );
        let mut data = [0; 5 + 2 * TRIGGER_EFFECT];
        data[..5].copy_from_slice(&[4, 0, 12, 1, 2]);
        data[5..15].fill(0xab);
        data[15..].fill(0xcd);
        assert_eq!(
            Event::parse(12, &data),
            Some(Event::Adaptive(4, [12, 1, 2], [0xab; 10], [0xcd; 10]))
        );
        assert_eq!(Event::parse(12, &data[..24]), None);
        assert_eq!(Event::parse(8, &[]), None);
        assert_eq!(Event::parse(6, &data[..9]), None);
    }

    #[test]
    fn coalesces_only_adjacent_updates_for_the_same_controller() {
        let mut queue = Pending {
            events: VecDeque::new(),
            accepting: true,
        };
        for event in [
            Event::Rumble(0, 1, 2),
            Event::Rumble(0, 3, 4),
            Event::Rumble(1, 5, 6),
            Event::Motion(0, 1, 60),
            Event::Rumble(0, 7, 8),
        ] {
            queue.push(event);
        }
        assert_eq!(
            queue.events,
            [
                Event::Rumble(0, 3, 4),
                Event::Rumble(1, 5, 6),
                Event::Motion(0, 1, 60),
                Event::Rumble(0, 7, 8),
            ]
        );
    }
}
