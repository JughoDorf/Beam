use std::{
    sync::{
        Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    time::{Duration, Instant},
};

use crate::{frame_observer::FrameObserver, transport};

pub use beam_client_core::network::NetworkObservation;

#[derive(Default)]
struct State {
    frames: FrameObserver,
    sample: NetworkObservation,
    decode_at: Option<Instant>,
}

static STATE: std::sync::LazyLock<Mutex<State>> =
    std::sync::LazyLock::new(|| Mutex::new(State::default()));
static POOR: AtomicBool = AtomicBool::new(false);
static VIDEO_JITTER: AtomicU32 = AtomicU32::new(0);
static MAX_REORDER_WAIT: AtomicU32 = AtomicU32::new(0);

pub(super) fn record_video_jitter(jitter_us: u32) {
    VIDEO_JITTER.store(jitter_us, Ordering::Relaxed);
}

pub(super) fn record_reorder_wait(wait: Duration) {
    MAX_REORDER_WAIT.fetch_max(wait.as_millis() as u32, Ordering::Relaxed);
}

pub(super) fn reset() {
    VIDEO_JITTER.store(0, Ordering::Relaxed);
    MAX_REORDER_WAIT.store(0, Ordering::Relaxed);
    *STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = State::default();
    POOR.store(false, Ordering::Relaxed);
}

/// The wire counts are sampled before decoding and presentation.
pub fn network_observation() -> NetworkObservation {
    let mut sample = {
        let state = STATE
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let mut sample = state.sample;
        if state
            .decode_at
            .is_none_or(|at| at.elapsed() >= Duration::from_secs(3))
        {
            sample.decode_us = 0;
        }
        sample
    };
    if let Some((rtt, spread)) = transport::running_rtt() {
        sample.rtt_ms = rtt.min(10_000);
        sample.rtt_spread_ms = spread.min(10_000);
    }
    sample.poor = POOR.load(Ordering::Relaxed);
    sample.video_jitter_us = VIDEO_JITTER.load(Ordering::Relaxed);
    sample.max_reorder_wait_ms = MAX_REORDER_WAIT.load(Ordering::Relaxed);
    sample
}

pub(super) fn wire_observation() -> NetworkObservation {
    STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .sample
}

pub(super) fn record_decode(decode_us: u64) {
    let mut state = STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    state.sample.decode_us = decode_us.min(1_000_000) as u32;
    state.decode_at = Some(Instant::now());
}

pub(super) fn record_packet_block(expected: usize, missing: usize, recovered: u32) {
    let mut state = STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    state.sample.packets_expected += expected as u64;
    state.sample.packets_missing += missing as u64;
    state.sample.packets_recovered += u64::from(recovered);
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_network_video_frame(index: u32, complete: bool) {
    let mut state = STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let delta = state.frames.observe(0, index, complete);
    if delta.new_frame != 0 {
        state.sample.received += u64::from(delta.received);
        state.sample.lost += u64::from(delta.lost);
        state.sample.observed_at = Some(Instant::now());
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_network_connection_poor(poor: bool) {
    POOR.store(poor, Ordering::Relaxed);
}
