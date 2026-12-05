#[cfg(test)]
use beam_client_core::input_queue::MOTION_LIMIT;
use beam_client_core::input_queue::{Admission, MAX_PENDING, admission};

use std::{
    collections::VecDeque,
    slice,
    sync::{
        Condvar, Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

mod desktop;
mod gamepad;
mod wire;

const MAX_TEXT_BYTES: u32 = 4096;
const HEADER_SIZE: usize = 8;
const FIXED_PACKET_SIZE: usize = 40;
const MOTION_INTERVAL: Duration = Duration::from_millis(1);
const MAX_CONTROL_STALL: Duration = Duration::from_secs(5);
const RELATIVE_LEGACY: u32 = 6;
const RELATIVE: u32 = 7;
const ABSOLUTE: u32 = 5;
const CONTROLLER_LEGACY: u32 = 13;
const CONTROLLER: u32 = 12;
const TEXT: u32 = 23;
const PEN: u32 = 0x5500_0003;
const TOUCH: u32 = 0x5500_0002;
const SENSOR: u32 = 0x5500_0006;
const ARRIVAL: u32 = 0x5500_0004;
const CONTROLLER_TOUCH: u32 = 0x5500_0005;
const BATTERY: u32 = 0x5500_0007;
const SINGLE_CONTROLLER: u32 = 10;
const HAPTICS: u32 = 13;

const RELIABLE: u32 = 1;
const NOT_RUNNING: i32 = -2;
const UNSUPPORTED: i32 = -5501;
const GEN3: u32 = 1;
const GEN5: u32 = 2;
const SUNSHINE: u32 = 4;
const PEN_TOUCH: u32 = 8;
const WHOLE_WHEEL_STEPS: u32 = 16;
const CONTROLLER_SENSORS: u32 = 32;

const SUCCESS: i32 = 0;
const INTERRUPTED: i32 = 1;
const QUEUE_FULL: i32 = 2;
const INVALID: i32 = -1;

unsafe extern "C" {
    static mut AppVersionQuad: [i32; 4];
    static mut SunshineFeatureFlags: u32;
    fn flushInputOnControlStream();
    fn isControlDataInTransit() -> bool;
    fn beam_control_input_backpressure() -> bool;
}

static POLICY: AtomicU32 = AtomicU32::new(0);

fn host_supports(flag: u32) -> bool {
    POLICY.load(Ordering::Acquire) & flag != 0
}

fn moving(event: u8) -> bool {
    matches!(event, 0 | 3)
}

fn floats<const N: usize>(bytes: &mut [u8], components: [f32; N]) {
    for (output, value) in bytes.chunks_exact_mut(4).zip(components) {
        output.copy_from_slice(&value.to_le_bytes());
    }
}

struct Packet {
    bytes: [u8; FIXED_PACKET_SIZE],
    len: u8,
    channel: u8,
    flags: u32,
}

impl Packet {
    fn with_header(magic: u32, length: u8, channel: u8, flags: u32) -> Self {
        let mut bytes = [0; FIXED_PACKET_SIZE];
        bytes[..4].copy_from_slice(&(u32::from(length) - 4).to_be_bytes());
        bytes[4..8].copy_from_slice(&magic.to_le_bytes());
        Self {
            bytes,
            len: length,
            channel,
            flags,
        }
    }

    fn magic(&self) -> u32 {
        u32::from_le_bytes([self.bytes[4], self.bytes[5], self.bytes[6], self.bytes[7]])
    }

    fn batch(&self) -> Batch {
        match (self.magic(), self.len) {
            (RELATIVE_LEGACY | RELATIVE, 12) => Batch::Relative,
            (ABSOLUTE, 18) => Batch::Absolute,
            (PEN, 36) if moving(self.bytes[8]) => Batch::Pen,
            (TOUCH, 36) if self.flags == 0 && moving(self.bytes[8]) => Batch::Touch,
            (CONTROLLER_TOUCH, 28) if self.flags == 0 && moving(self.bytes[9]) => {
                Batch::ControllerTouch
            }
            (CONTROLLER_LEGACY | CONTROLLER, 34) => Batch::Controller,
            (SENSOR, 24) if self.flags == 0 => Batch::Sensor,
            _ => Batch::None,
        }
    }

    fn haptics(&self) -> bool {
        self.magic() == HAPTICS && self.len == 10 && self.channel == 0
    }

    fn gamepad(&self) -> bool {
        matches!(
            (self.magic(), self.len),
            (SINGLE_CONTROLLER, 28)
                | (CONTROLLER_LEGACY | CONTROLLER, 34)
                | (ARRIVAL, 16)
                | (CONTROLLER_TOUCH, 28)
                | (SENSOR, 24)
                | (BATTERY, 12)
        )
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Batch {
    Relative,
    Absolute,
    Pen,
    Touch,
    Controller,
    ControllerTouch,
    Sensor,
    None,
}

enum Event {
    Relative {
        packet: Packet,
        delta: [i64; 2],
    },
    Fixed(Packet),
    Text {
        text: Box<str>,
        channel: u8,
        flags: u32,
    },
}

struct Queued {
    event: Event,
    #[cfg(feature = "windows-viewer")]
    at: Instant,
}

impl Queued {
    fn new(event: Event) -> Self {
        Self {
            event,
            #[cfg(feature = "windows-viewer")]
            at: Instant::now(),
        }
    }
}

impl From<Packet> for Event {
    fn from(packet: Packet) -> Self {
        if packet.batch() == Batch::Relative {
            let delta = [8, 10].map(|offset| {
                i64::from(i16::from_be_bytes([
                    packet.bytes[offset],
                    packet.bytes[offset + 1],
                ]))
            });
            Self::Relative { packet, delta }
        } else {
            Self::Fixed(packet)
        }
    }
}

impl Event {
    fn pointer_motion(&self) -> bool {
        matches!(self.batch(), Batch::Relative | Batch::Absolute)
    }

    fn batch(&self) -> Batch {
        match self {
            Self::Relative { .. } => Batch::Relative,
            Self::Fixed(packet) => packet.batch(),
            Self::Text { .. } => Batch::None,
        }
    }

    fn merge(&mut self, newer: &Self) -> bool {
        match (self, newer) {
            (
                Self::Relative { packet, delta },
                Self::Relative {
                    packet: next,
                    delta: addition,
                },
            ) if packet.magic() == next.magic()
                && packet.channel == next.channel
                && packet.flags == next.flags =>
            {
                for (value, addition) in delta.iter_mut().zip(addition) {
                    *value = value.saturating_add(*addition);
                }
                true
            }
            (Self::Fixed(packet), Self::Fixed(next))
                if packet.magic() == next.magic()
                    && packet.len == next.len
                    && packet.channel == next.channel
                    && packet.flags == next.flags =>
            {
                let compatible = match packet.batch() {
                    Batch::Absolute => true,
                    Batch::Pen => packet.bytes[8..11] == next.bytes[8..11],
                    Batch::Touch => {
                        packet.bytes[8] == next.bytes[8]
                            && packet.bytes[12..16] == next.bytes[12..16]
                    }
                    Batch::Controller => {
                        packet.bytes[10..14] == next.bytes[10..14]
                            && packet.bytes[16..18] == next.bytes[16..18]
                            && packet.bytes[30..32] == next.bytes[30..32]
                    }
                    Batch::ControllerTouch => {
                        packet.bytes[8..10] == next.bytes[8..10]
                            && packet.bytes[11..16] == next.bytes[11..16]
                    }
                    Batch::Sensor => packet.bytes[8..10] == next.bytes[8..10],
                    Batch::Relative | Batch::None => false,
                };
                if compatible {
                    packet.bytes = next.bytes;
                }
                compatible
            }
            _ => false,
        }
    }

    fn send(self, wire: &mut wire::Sender, more: bool) -> bool {
        match self {
            Self::Relative { delta: [0, 0], .. } => {
                if !more {
                    unsafe { flushInputOnControlStream() };
                }
                true
            }
            Self::Relative { mut packet, delta } => send_delta(delta, |part, remaining| {
                packet.bytes[8..10].copy_from_slice(&part[0].to_be_bytes());
                packet.bytes[10..12].copy_from_slice(&part[1].to_be_bytes());
                wire.send(&mut packet, remaining || more)
            }),
            Self::Fixed(mut packet) => wire.send(&mut packet, more),
            Self::Text {
                text,
                channel,
                flags,
            } => send_text(wire, &text, channel, flags, more),
        }
    }
}

fn send_delta(mut delta: [i64; 2], mut send: impl FnMut([i16; 2], bool) -> bool) -> bool {
    while delta != [0, 0] {
        let part = delta.map(|value| value.clamp(i64::from(i16::MIN), i64::from(i16::MAX)) as i16);
        for (value, sent) in delta.iter_mut().zip(part) {
            *value -= i64::from(sent);
        }
        if !send(part, delta != [0, 0]) {
            return false;
        }
    }
    true
}

#[derive(Clone, Copy, Default)]
pub struct InputQueueStats {
    pub peak_pending: u32,
    pub merged_events: u64,
    pub discarded_motion: u64,
    pub reliable_overflows: u32,
}

#[derive(Default)]
struct Pending {
    events: VecDeque<Queued>,
    overflow: bool,
    stats: InputQueueStats,
}

impl Pending {
    fn offer(&mut self, event: Event) -> i32 {
        let discarded = match admission(
            &mut self.events,
            &event,
            |queued, next| queued.event.merge(next),
            |queued| queued.event.pointer_motion(),
            Event::pointer_motion,
        ) {
            Admission::Merged => {
                self.stats.merged_events += 1;
                return SUCCESS;
            }
            Admission::DropMotion => {
                self.stats.discarded_motion += 1;
                return SUCCESS;
            }
            Admission::Full => return QUEUE_FULL,
            Admission::Queue { discarded_motion } => discarded_motion,
        };
        self.stats.discarded_motion += u64::from(discarded);
        self.push(event);
        SUCCESS
    }

    fn push(&mut self, event: Event) {
        self.events.push_back(Queued::new(event));
        self.stats.peak_pending = self.stats.peak_pending.max(self.events.len() as u32);
    }
}

static ACCEPTING: AtomicBool = AtomicBool::new(false);
static PENDING: Mutex<Pending> = Mutex::new(Pending {
    events: VecDeque::new(),
    overflow: false,
    stats: InputQueueStats {
        peak_pending: 0,
        merged_events: 0,
        discarded_motion: 0,
        reliable_overflows: 0,
    },
});
static READY: Condvar = Condvar::new();
static WORKER: Mutex<Option<JoinHandle<()>>> = Mutex::new(None);
#[cfg(feature = "windows-viewer")]
use crate::viewer::{Percentile, telemetry::Histogram};
#[cfg(feature = "windows-viewer")]
static INPUT_DELAY: std::sync::LazyLock<Mutex<(Histogram, Histogram)>> =
    std::sync::LazyLock::new(|| Mutex::new((Histogram::default(), Histogram::default())));

#[cfg(feature = "windows-viewer")]
pub(super) fn input_delay() -> (Option<Percentile>, Option<Percentile>) {
    let delays = INPUT_DELAY
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    (delays.0.p95(), delays.1.p95())
}

#[cfg(feature = "windows-viewer")]
pub(super) fn stats() -> InputQueueStats {
    PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .stats
}

fn enqueue(event: Event) -> i32 {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if !beam_input_running() {
        return INTERRUPTED;
    }
    let waiting = pending.events.len() <= 1;
    let result = pending.offer(event);
    if waiting && result == SUCCESS {
        READY.notify_one();
    }
    if result == QUEUE_FULL {
        fail_overflow(&mut pending);
    }
    result
}

fn fail_overflow(pending: &mut Pending) {
    pending.overflow = true;
    pending.stats.reliable_overflows += 1;
    ACCEPTING.store(false, Ordering::Release);
    pending.events.clear();
    READY.notify_all();
}

fn enqueue_arrival(arrival: Packet, neutral: Packet) -> i32 {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if !beam_input_running() {
        return INTERRUPTED;
    }
    if pending.events.len() > MAX_PENDING - 2 {
        fail_overflow(&mut pending);
        return QUEUE_FULL;
    }
    let waiting = pending.events.len() <= 1;
    pending.push(arrival.into());
    pending.push(neutral.into());
    if waiting {
        READY.notify_one();
    }
    SUCCESS
}

fn take(mouse_due: Instant, pen_due: Instant) -> Option<(Queued, bool)> {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    loop {
        let accepting = beam_input_running();
        let Some(front) = pending.events.front() else {
            if !accepting {
                return None;
            }
            pending = READY
                .wait(pending)
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            continue;
        };

        let due = match front.event.batch() {
            Batch::Relative | Batch::Absolute => Some(mouse_due),
            Batch::Pen => Some(pen_due),
            _ => None,
        };
        if accepting
            && pending.events.len() == 1
            && let Some(wait) = due.and_then(|due| due.checked_duration_since(Instant::now()))
        {
            // Flush earlier input before a pacing pause. Leave this event in
            // the queue so its producer can coalesce the next motion sample.
            drop(pending);
            unsafe { flushInputOnControlStream() };
            pending = PENDING
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            let (guard, _) = READY
                .wait_timeout_while(pending, wait, |state| {
                    beam_input_running() && state.events.len() == 1
                })
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            pending = guard;
            continue;
        }
        let queued = pending.events.pop_front()?;
        let batch = queued.event.pointer_motion() && !pending.events.is_empty();
        return Some((queued, batch));
    }
}

fn wait_while_running(duration: Duration) -> bool {
    let lock = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let _result = READY
        .wait_timeout_while(lock, duration, |_| beam_input_running())
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    beam_input_running()
}

fn send_text(wire: &mut wire::Sender, text: &str, channel: u8, flags: u32, more: bool) -> bool {
    // Legacy NVIDIA hosts need the preceding keyboard input to be processed
    // before text arrives, since keyboard and text use separate channels.
    if !wire.desktop() {
        if !more {
            // A filtered last event must still release a preceding batch.
            unsafe { flushInputOnControlStream() };
        }
        return true;
    }
    if !beam_input_running() {
        return true;
    }
    unsafe { flushInputOnControlStream() };
    let deadline = Instant::now() + MAX_CONTROL_STALL;
    while unsafe { isControlDataInTransit() } {
        if Instant::now() >= deadline {
            transport_error(crate::INPUT_STALLED);
            return false;
        }
        if !wait_while_running(Duration::from_millis(10)) {
            return true;
        }
    }
    if !wait_while_running(Duration::from_millis(50)) {
        return true;
    }

    let mut packet = Packet::with_header(TEXT, HEADER_SIZE as u8, channel, flags);
    for (index, character) in text.char_indices() {
        if !beam_input_running() {
            return true;
        }
        let length = character
            .encode_utf8(&mut packet.bytes[HEADER_SIZE..HEADER_SIZE + 4])
            .len();
        packet.bytes[..4].copy_from_slice(&(4 + length as u32).to_be_bytes());
        packet.len = (HEADER_SIZE + length) as u8;
        if !wire.send(&mut packet, index + length < text.len() || more) {
            return false;
        }
    }
    true
}

fn wait_for_control_window() -> bool {
    if !unsafe { beam_control_input_backpressure() } {
        return true;
    }
    unsafe { flushInputOnControlStream() };
    let deadline = Instant::now() + MAX_CONTROL_STALL;
    loop {
        if !wait_while_running(Duration::from_millis(2)) {
            return false;
        }
        if !unsafe { beam_control_input_backpressure() } {
            return true;
        }
        if Instant::now() >= deadline {
            transport_error(crate::INPUT_STALLED);
            return false;
        }
    }
}

fn run(mut wire: wire::Sender) {
    crate::socket::prioritize_input();
    let mut mouse_due = Instant::now();
    let mut pen_due = mouse_due;
    while let Some((queued, more)) = take(mouse_due, pen_due) {
        match queued.event.batch() {
            Batch::Relative | Batch::Absolute => mouse_due = Instant::now() + MOTION_INTERVAL,
            Batch::Pen => pen_due = Instant::now() + MOTION_INTERVAL,
            _ => {}
        }
        #[cfg(feature = "windows-viewer")]
        let queued_us = queued.at.elapsed().as_micros() as u64;
        #[cfg(feature = "windows-viewer")]
        let measured = !matches!(&queued.event, Event::Fixed(packet) if packet.haptics());
        if !queued.event.send(&mut wire, more) {
            break;
        }
        #[cfg(feature = "windows-viewer")]
        if measured {
            let mut delays = INPUT_DELAY
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            delays.0.record(queued_us);
            delays.1.record(queued.at.elapsed().as_micros() as u64);
        }
    }
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    ACCEPTING.store(false, Ordering::Release);
    pending.events.clear();
    let overflow = std::mem::take(&mut pending.overflow);
    drop(pending);
    if overflow {
        transport_error(crate::INPUT_QUEUE_OVERFLOW);
    }
}

fn transport_error(code: i32) {
    crate::transport::beam_transport_terminated(code);
}
fn beam_input_running() -> bool {
    ACCEPTING.load(Ordering::Acquire)
}

pub(super) fn initialize() -> i32 {
    // RTSP has finished, so the native transport has already set these
    // negotiated values. The session owner serializes start and stop.
    let [major, minor, build, flavor] = unsafe { AppVersionQuad };
    let features = unsafe { SunshineFeatureFlags };
    let mut policy = match major {
        3 => GEN3,
        5.. => GEN5,
        _ => 0,
    };
    if flavor < 0 {
        policy |= SUNSHINE;
    } else if (major, minor, build) >= (7, 1, 409) {
        policy |= WHOLE_WHEEL_STEPS;
    }
    if features & 1 != 0 {
        policy |= PEN_TOUCH;
    }
    if features & 2 != 0 {
        policy |= CONTROLLER_SENSORS;
    }
    desktop::reset();
    #[cfg(feature = "windows-viewer")]
    {
        *INPUT_DELAY
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) =
            (Histogram::default(), Histogram::default());
    }
    POLICY.store(policy, Ordering::Release);
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    pending.stats = InputQueueStats::default();
    if pending.events.try_reserve_exact(MAX_PENDING).is_err() {
        return INVALID;
    }
    SUCCESS
}

pub(super) fn start(request: &super::Connection) -> i32 {
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if worker.is_some() {
        return INVALID;
    }
    let [major, minor, build, _] = unsafe { AppVersionQuad };
    let version = (major, minor, build);
    let wire = match wire::Sender::new(version, request) {
        Ok(wire) => wire,
        Err(error) => return error,
    };
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    match thread::Builder::new()
        .name("Beam input".into())
        .spawn(|| run(wire))
    {
        Ok(handle) => {
            *worker = Some(handle);
            // Hosts before 7.1 may reject the haptics enable packet.
            if version >= (7, 1, 0) {
                pending.push(gamepad::haptics().into());
            }
            ACCEPTING.store(true, Ordering::Release);
            SUCCESS
        }
        Err(error) => error.raw_os_error().unwrap_or(INVALID),
    }
}

pub(super) fn stop() {
    {
        let _pending = PENDING
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        ACCEPTING.store(false, Ordering::Release);
        READY.notify_all();
    }
    let worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .take();
    if let Some(worker) = worker {
        let _ = worker.join();
    }
}

unsafe fn enqueue_text(data: *const u8, size: u32, channel: u8, flags: u32) -> i32 {
    if size == 0 {
        return SUCCESS;
    }
    if data.is_null() || size > MAX_TEXT_BYTES {
        return INVALID;
    }
    if !beam_input_running() {
        return INTERRUPTED;
    }
    let bytes = unsafe { slice::from_raw_parts(data, size as usize) };
    let Ok(text) = str::from_utf8(bytes) else {
        return INVALID;
    };
    let mut copy = String::new();
    if copy.try_reserve_exact(text.len()).is_err() {
        return INVALID;
    }
    copy.push_str(text);
    enqueue(Event::Text {
        text: copy.into_boxed_str(),
        channel,
        flags,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn packet(magic: u32, length: usize, flags: u32) -> Packet {
        Packet::with_header(magic, length as u8, 8, flags)
    }

    fn relative(x: i16, y: i16) -> Event {
        let mut relative = packet(RELATIVE, 12, 1);
        relative.bytes[8..10].copy_from_slice(&x.to_be_bytes());
        relative.bytes[10..12].copy_from_slice(&y.to_be_bytes());
        relative.into()
    }

    #[test]
    fn relative_batches_do_not_cross_a_click_and_keep_large_deltas() {
        let mut pending = Pending::default();
        pending.offer(relative(30_000, -30_000));
        pending.offer(relative(30_000, -30_000));
        pending.offer(packet(8, 9, 1).into());
        pending.offer(relative(1, 1));
        assert_eq!(pending.events.len(), 3);
        let Some(Event::Relative { delta, .. }) =
            pending.events.pop_front().map(|queued| queued.event)
        else {
            panic!("expected a relative motion");
        };
        let mut parts = Vec::new();
        assert!(send_delta(delta, |part, more| {
            parts.push((part, more));
            true
        }));
        assert_eq!(
            parts,
            [([32_767, -32_768], true), ([27_233, -27_232], false)]
        );
    }

    #[test]
    fn keeps_controller_buttons_and_active_mask_transitions() {
        fn controller(mask: u8, button: u8, axis: u8) -> Event {
            let mut pad = packet(CONTROLLER, 34, 1);
            pad.bytes[12] = mask;
            pad.bytes[16] = button;
            pad.bytes[20] = axis;
            pad.into()
        }
        let mut pending = Pending::default();
        pending.offer(controller(1, 0, 7));
        pending.offer(controller(1, 0, 21));
        pending.offer(controller(1, 1, 28));
        pending.offer(controller(0, 1, 29));
        assert_eq!(pending.events.len(), 3);
        let Some(Event::Fixed(pad)) = pending.events.front().map(|queued| &queued.event) else {
            panic!("expected controller input");
        };
        assert_eq!(pad.bytes[20], 21);
    }

    #[test]
    fn keeps_reliable_gyro_reset_and_enforces_queue_bound() {
        let mut pending = Pending::default();
        let mut moving = packet(SENSOR, 24, 0);
        moving.bytes[9] = 2;
        pending.offer(moving.into());
        let mut reset = packet(SENSOR, 24, 1);
        reset.bytes[9] = 2;
        pending.offer(reset.into());
        assert_eq!(pending.events.len(), 2);
        for _ in 2..MAX_PENDING {
            assert_eq!(pending.offer(packet(8, 9, 1).into()), SUCCESS);
        }
        assert_eq!(pending.offer(packet(8, 9, 1).into()), QUEUE_FULL);
    }

    #[test]
    fn movement_burst_reserves_room_for_an_ordered_key_release() {
        let mut pending = Pending::default();
        for i in 0..MOTION_LIMIT {
            let event = if i % 2 == 0 {
                relative(1, -1)
            } else {
                packet(ABSOLUTE, 18, RELIABLE).into()
            };
            assert_eq!(pending.offer(event), SUCCESS);
        }
        for _ in 0..MAX_PENDING {
            assert_eq!(pending.offer(relative(1, 0)), SUCCESS);
        }
        assert_eq!(pending.events.len(), MOTION_LIMIT);
        assert_eq!(pending.stats.discarded_motion, MAX_PENDING as u64);
        assert_eq!(pending.offer(packet(3, 14, RELIABLE).into()), SUCCESS);
        assert_eq!(pending.offer(packet(4, 14, RELIABLE).into()), SUCCESS);
        let keys: Vec<_> = pending
            .events
            .into_iter()
            .filter_map(|entry| {
                if let Event::Fixed(packet) = entry.event {
                    matches!(packet.magic(), 3 | 4).then_some(packet.magic())
                } else {
                    None
                }
            })
            .collect();
        assert_eq!(keys, [3, 4]);
    }

    #[test]
    fn merges_pen_motion_only_with_matching_buttons_and_tool() {
        fn pen(event: u8, tool: u8, buttons: u8) -> Event {
            let mut pen = packet(PEN, 36, 1);
            pen.bytes[8..11].copy_from_slice(&[event, tool, buttons]);
            pen.into()
        }
        let mut pending = Pending::default();
        pending.offer(pen(3, 1, 0));
        pending.offer(pen(3, 1, 0));
        pending.offer(pen(3, 1, 1));
        pending.offer(pen(3, 2, 1));
        pending.offer(pen(2, 2, 1));
        pending.offer(pen(3, 2, 1));
        assert_eq!(pending.events.len(), 5);
    }
}
