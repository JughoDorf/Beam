use crate::{network_observation, transport};
#[cfg(test)]
use beam_client_core::recovery::REFERENCE_CAPACITY;
use beam_client_core::recovery::{Recovery, Reference, Requests};
use std::{
    collections::VecDeque,
    sync::{
        Condvar, Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

const FEC_CAPACITY: usize = 8;
const FEC_BYTES: usize = 21;
const ACK_TYPE: i16 = 0x0350;
const FEC_TYPE: i16 = 0x5502;
const PING_TYPE: i16 = 0x0200;
const PING_INTERVAL: Duration = Duration::from_millis(100);
const STATS_INTERVAL: Duration = Duration::from_millis(50);
const HEALTH_INTERVAL: Duration = Duration::from_secs(3);
const GENERIC: u8 = 0;
const URGENT: u8 = 1;
const RELIABLE: u32 = 1;
const UNSEQUENCED: u32 = 2;

#[repr(C)]
#[derive(Clone, Copy)]
struct Config {
    idr: i16,
    invalidate: i16,
    loss_stats: i16,
    periodic: bool,
    sunshine: bool,
    references: bool,
}

unsafe extern "C" {
    fn beam_recovery_config() -> Config;
    fn beam_recovery_send(
        message_type: i16,
        data: *const u8,
        length: i16,
        channel: u8,
        flags: u32,
        more: bool,
        discard_reply: bool,
    ) -> i32;
}

struct Pending {
    active: bool,
    references_enabled: bool,
    fec_enabled: bool,
    recovery: Requests,
    fec: VecDeque<[u8; FEC_BYTES]>,
}

impl Pending {
    const fn new() -> Self {
        Self {
            active: false,
            references_enabled: false,
            fec_enabled: false,
            recovery: Requests::new(),
            fec: VecDeque::new(),
        }
    }
}

#[derive(Default)]
struct Health {
    last_seen: u32,
    last_good: u32,
    first: Option<Instant>,
    window: Option<Instant>,
    seen: u64,
    good: u64,
    last_loss: u64,
    poor: bool,
}

impl Health {
    fn seen(&mut self, frame: u32, now: Instant) -> Option<bool> {
        let previous = self.last_seen;
        let distance = frame.wrapping_sub(previous);
        if self.first.is_some() && distance > i32::MAX as u32 {
            return None;
        }
        self.last_seen = frame;
        let first = *self.first.get_or_insert(now);
        if now.saturating_duration_since(first) < HEALTH_INTERVAL {
            return None;
        }
        let mut update = None;
        if self.window.is_none_or(|at| now - at >= HEALTH_INTERVAL) {
            if self.seen != 0 {
                let loss = 100 - self.good.min(self.seen) * 100 / self.seen;
                let previous = self.poor;
                if loss >= 30 || (loss >= 15 && self.last_loss >= 15) {
                    self.poor = true;
                } else if loss <= 5 {
                    self.poor = false;
                }
                if self.poor != previous {
                    update = Some(self.poor);
                }
                self.last_loss = loss;
            }
            self.window = Some(now);
            self.seen = 0;
            self.good = 0;
        }
        self.seen += u64::from(distance);
        update
    }
}

static PENDING: Mutex<Pending> = Mutex::new(Pending::new());
static READY: Condvar = Condvar::new();
static WORKER: Mutex<Option<JoinHandle<()>>> = Mutex::new(None);
static HEALTH: std::sync::LazyLock<Mutex<Health>> =
    std::sync::LazyLock::new(|| Mutex::new(Health::default()));
static VIDEO: AtomicBool = AtomicBool::new(false);
static KEYFRAME_REQUESTS: AtomicU32 = AtomicU32::new(0);

pub(super) fn reset() {
    *HEALTH
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = Health::default();
    VIDEO.store(false, Ordering::Release);
    KEYFRAME_REQUESTS.store(0, Ordering::Relaxed);
}

pub(super) fn keyframe_requests() -> u32 {
    KEYFRAME_REQUESTS.load(Ordering::Relaxed)
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_recovery_has_video() -> bool {
    VIDEO.load(Ordering::Acquire)
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn connectionSawFrame(frame: u32) {
    VIDEO.store(true, Ordering::Release);
    network_observation::beam_network_video_frame(frame, false);
    let update = HEALTH
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .seen(frame, Instant::now());
    if let Some(poor) = update {
        network_observation::beam_network_connection_poor(poor);
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn connectionReceivedCompleteFrame(frame: u32, ltr: bool) {
    {
        let mut health = HEALTH
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        health.last_good = frame;
        health.good += 1;
    }
    if ltr {
        let mut pending = PENDING
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if pending.active && pending.references_enabled && pending.fec_enabled {
            pending.recovery.push_ref(Reference::Ack(frame));
            READY.notify_one();
        }
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn LiRequestIdrFrame() {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if pending.active {
        pending.recovery.request_key();
        READY.notify_one();
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn connectionDetectedFrameLoss(first: u32, last: u32) {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if pending.active {
        if pending.references_enabled {
            pending.recovery.push_ref(Reference::Lost(first, last));
        } else {
            pending.recovery.request_key();
        }
        READY.notify_one();
    }
}

pub(super) fn report_frame_fec(report: &[u8; FEC_BYTES]) {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if pending.active && pending.fec_enabled && pending.fec.len() < FEC_CAPACITY {
        pending.fec.push_back(*report);
    }
}

struct Pulse {
    reports: [[u8; FEC_BYTES]; FEC_CAPACITY],
    count: usize,
}

fn take(next: &mut Instant, interval: Duration) -> Option<(Recovery, Option<Pulse>)> {
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    loop {
        if !pending.active {
            return None;
        }
        let now = Instant::now();
        let pulse = if *next <= now {
            *next = now + interval;
            let mut pulse = Pulse {
                reports: [[0; FEC_BYTES]; FEC_CAPACITY],
                count: pending.fec.len(),
            };
            for (target, report) in pulse.reports.iter_mut().zip(pending.fec.drain(..)) {
                *target = report;
            }
            Some(pulse)
        } else {
            None
        };
        let recovery = pending.recovery.take();
        if pulse.is_some() || !matches!(recovery, Recovery::None) {
            return Some((recovery, pulse));
        }
        (pending, _) = READY
            .wait_timeout(pending, *next - now)
            .unwrap_or_else(std::sync::PoisonError::into_inner);
    }
}

fn send(
    message_type: i16,
    bytes: &[u8],
    channel: u8,
    flags: u32,
    more: bool,
    discard_reply: bool,
) -> Result<(), i32> {
    let result = unsafe {
        beam_recovery_send(
            message_type,
            bytes.as_ptr(),
            bytes.len() as i16,
            channel,
            flags,
            more,
            discard_reply,
        )
    };
    if result == 0 { Ok(()) } else { Err(result) }
}

fn reference_range(first: u32, last: u32) -> [u8; 24] {
    let mut payload = [0; 24];
    payload[..4].copy_from_slice(&first.to_le_bytes());
    payload[8..12].copy_from_slice(&last.to_le_bytes());
    payload
}

fn legacy_loss(last_good: u32) -> [u8; 32] {
    let mut payload = [0; 32];
    payload[4..8].copy_from_slice(&50_u32.to_le_bytes());
    payload[8..12].copy_from_slice(&1000_u32.to_le_bytes());
    payload[12..20].copy_from_slice(&u64::from(last_good).to_le_bytes());
    payload[28..32].copy_from_slice(&20_u32.to_le_bytes());
    payload
}

fn send_recovery(config: Config, recovery: Recovery) -> Result<(), i32> {
    match recovery {
        Recovery::None => {}
        Recovery::Key if config.idr >= 0 => {
            send(config.idr, &[0, 0], URGENT, RELIABLE, false, true)?;
            KEYFRAME_REQUESTS.fetch_add(1, Ordering::Relaxed);
        }
        Recovery::Key => {
            let last = HEALTH
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .last_seen;
            send(
                config.invalidate,
                &reference_range(last.saturating_sub(32), last),
                URGENT,
                RELIABLE,
                false,
                true,
            )?;
        }
        Recovery::References(batch) => {
            for frame in &batch.acks[..batch.count] {
                send(
                    ACK_TYPE,
                    &u64::from(*frame).to_le_bytes(),
                    URGENT,
                    RELIABLE,
                    false,
                    false,
                )?;
            }
            if let Some((first, last)) = batch.range {
                let bytes = reference_range(first, last);
                send(config.invalidate, &bytes, URGENT, RELIABLE, false, true)?;
            }
        }
    }
    Ok(())
}

fn send_pulse(config: Config, pulse: Pulse) -> Result<(), i32> {
    if !config.periodic {
        let last = HEALTH
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .last_good;
        return send(
            config.loss_stats,
            &legacy_loss(last),
            GENERIC,
            0,
            false,
            false,
        );
    }
    for (index, report) in pulse.reports[..pulse.count].iter().enumerate() {
        send(
            FEC_TYPE,
            report,
            GENERIC,
            UNSEQUENCED,
            index + 1 < pulse.count,
            false,
        )?;
    }
    // A reliable packet makes ENet re-measure RTT even during read-only sessions.
    send(
        PING_TYPE,
        &[4, 0, 0, 0, 0, 0, 0, 0],
        GENERIC,
        RELIABLE,
        false,
        false,
    )
}

fn run(config: Config) -> Result<(), i32> {
    let mut next = Instant::now();
    let interval = if config.periodic {
        PING_INTERVAL
    } else {
        STATS_INTERVAL
    };
    while let Some((recovery, pulse)) = take(&mut next, interval) {
        send_recovery(config, recovery)?;
        if let Some(pulse) = pulse {
            send_pulse(config, pulse)?;
        }
    }
    Ok(())
}

pub(super) fn start() -> i32 {
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let mut pending = PENDING
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if worker.is_some() {
        return -1;
    }
    let config = unsafe { beam_recovery_config() };
    pending.recovery.reserve();
    pending.fec.reserve(FEC_CAPACITY);
    let result = thread::Builder::new()
        .name("BeamVideoRecovery".into())
        .spawn(move || {
            if let Err(error) = run(config)
                && !transport::beam_connection_interrupted()
            {
                transport::beam_transport_terminated(error);
            }
        });
    match result {
        Ok(thread) => {
            pending.references_enabled = config.references;
            pending.fec_enabled = config.periodic && config.sunshine;
            pending.active = true;
            *worker = Some(thread);
            0
        }
        Err(error) => error.raw_os_error().unwrap_or(-1),
    }
}

pub(super) fn stop() {
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    {
        let mut pending = PENDING
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        pending.active = false;
        pending.recovery.clear();
        pending.fec.clear();
        READY.notify_one();
    }
    if let Some(worker) = worker.take() {
        // The transport interrupt also cancels a pending legacy TCP reply.
        let _ = worker.join();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn idr_replaces_queued_reference_requests_and_a_full_queue_requests_idr() {
        let mut pending = Pending::new();
        pending.recovery.push_ref(Reference::Ack(1));
        pending.recovery.request_key();
        pending.recovery.push_ref(Reference::Lost(2, 3));
        assert!(matches!(pending.recovery.take(), Recovery::Key));
        assert!(matches!(pending.recovery.take(), Recovery::None));
        for frame in 0..=REFERENCE_CAPACITY {
            pending.recovery.push_ref(Reference::Ack(frame as u32));
        }
        assert!(matches!(pending.recovery.take(), Recovery::Key));
        assert!(matches!(pending.recovery.take(), Recovery::None));
    }

    #[test]
    fn reference_batches_preserve_ack_order_and_cover_all_valid_losses() {
        let mut pending = Pending::new();
        pending.recovery.push_ref(Reference::Lost(15, 17));
        pending.recovery.push_ref(Reference::Ack(20));
        pending.recovery.push_ref(Reference::Lost(19, 23));
        pending.recovery.push_ref(Reference::Ack(24));
        let Recovery::References(batch) = pending.recovery.take() else {
            panic!("reference messages were not retained");
        };
        assert_eq!(&batch.acks[..batch.count], &[20, 24]);
        assert_eq!(batch.range, Some((15, 23)));
        pending.recovery.push_ref(Reference::Lost(u32::MAX - 2, 3));
        assert!(matches!(pending.recovery.take(), Recovery::Key));
    }

    #[test]
    fn legacy_packet_fields_keep_original_sizes_and_little_endian_order() {
        assert_eq!(
            reference_range(0x1214, 0x1234)[..16],
            [0x14, 0x12, 0, 0, 0, 0, 0, 0, 0x34, 0x12, 0, 0, 0, 0, 0, 0]
        );
        assert_eq!(&reference_range(0, 8)[..8], &[0; 8]);
        let loss = legacy_loss(0x12345678);
        assert_eq!(&loss[4..12], &[50, 0, 0, 0, 232, 3, 0, 0]);
        assert_eq!(&loss[12..20], &[0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0]);
        assert_eq!(&loss[28..], &[20, 0, 0, 0]);
    }

    #[test]
    fn consecutive_loss_windows_trigger_warning_and_recovery_clears_it() {
        let now = Instant::now();
        let mut health = Health::default();
        assert_eq!(health.seen(0, now), None);
        assert_eq!(health.seen(10, now + HEALTH_INTERVAL), None);
        health.good = 8;
        assert_eq!(health.seen(20, now + HEALTH_INTERVAL * 2), None);
        health.good = 8;
        assert_eq!(health.seen(30, now + HEALTH_INTERVAL * 3), Some(true));
        health.good = 10;
        assert_eq!(health.seen(40, now + HEALTH_INTERVAL * 4), Some(false));
    }
}
