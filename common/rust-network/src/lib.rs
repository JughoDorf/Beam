//! Beam's Windows network policy and receive-side frame accounting.
#![deny(unsafe_op_in_unsafe_fn)]

pub mod audio_fec;
mod cadence;
pub mod latency;
#[cfg(test)]
mod link_emulation;
mod path;
mod policy;
pub mod video_fec;

use cadence::Cadence;
pub use cadence::FrameAdmission;
use policy::{Controller, Sample};

/// Convert the total stream budget to an encoder rate, using the established
/// GameStream rounding and capped allowances for audio and control traffic.
pub fn encoder_kbps(budget: i32, fec_percent: i32, audio_kbps: i32) -> i32 {
    let mut rate = i64::from(budget.max(0));
    if (0..=80).contains(&fec_percent) {
        rate = ((rate as f32) / (100.0 / (100 - fec_percent) as f32)) as i64;
    }
    rate -= i64::from(audio_kbps.max(0)).min(rate / 5);
    rate -= 500.min(rate / 10);
    rate.max(1) as i32
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_encoder_kbps(budget: i32, fec_percent: i32, audio_kbps: i32) -> i32 {
    encoder_kbps(budget, fec_percent, audio_kbps)
}

struct NetworkController {
    bitrate: Controller,
    cadence: Cadence,
    protection: path::Protection,
}

#[repr(C)]
struct StreamTarget {
    budget_kbps: i32,
    limit_fps: i32,
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_controller_new(
    ceiling_kbps: i32,
    fps: i32,
    quality_guard: u32,
) -> *mut NetworkController {
    Box::into_raw(Box::new(NetworkController {
        bitrate: Controller::new(ceiling_kbps, fps, quality_guard != 0),
        cadence: Cadence::new(fps),
        protection: path::Protection::default(),
    }))
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_controller_new_with_start(
    ceiling_kbps: i32,
    fps: i32,
    quality_guard: u32,
    initial_kbps: i32,
) -> *mut NetworkController {
    Box::into_raw(Box::new(NetworkController {
        bitrate: Controller::with_start(ceiling_kbps, fps, quality_guard != 0, initial_kbps),
        cadence: Cadence::new(fps),
        protection: path::Protection::default(),
    }))
}

/// Pass the current interval's optional path measurements before feedback.
#[unsafe(no_mangle)]
extern "C" fn beam_net_controller_observe_path(
    controller: &mut NetworkController,
    spread_ms: i32,
    missing_permille: i32,
    fec_ceiling: i32,
    now_ms: u64,
) -> i32 {
    let signal = path::Signal {
        spread_ms: spread_ms.clamp(0, 10_000),
        missing_permille: (0..=1000)
            .contains(&missing_permille)
            .then_some(missing_permille),
    };
    controller.bitrate.observe_path(signal);
    controller.protection.update(signal, fec_ceiling, now_ms)
}

/// The pointer was returned by beam_net_controller_new and is released once.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_net_controller_free(controller: *mut NetworkController) {
    if controller.is_null() {
        return;
    }
    // SAFETY: the caller is returning exclusive ownership of the allocation.
    drop(unsafe { Box::from_raw(controller) });
}

/// The caller owns a live controller and serializes updates.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_net_controller_update(
    controller: *mut NetworkController,
    sample: Sample,
    now_ms: u64,
    allow_recovery: u32,
) -> i32 {
    if controller.is_null() {
        return 0;
    }
    // SAFETY: the caller holds exclusive access for this update.
    unsafe { &mut *controller }
        .bitrate
        .update(sample, now_ms, allow_recovery != 0, 0)
}

/// The caller owns a live controller and serializes feedback with its other operations.
#[unsafe(no_mangle)]
extern "C" fn beam_net_controller_feedback(
    controller: &mut NetworkController,
    sample: Sample,
    now_ms: u64,
    rate_unresponsive: u32,
) -> StreamTarget {
    let was_at_floor = controller.bitrate.at_floor();
    let was_at_minimum_budget = controller.bitrate.at_minimum_budget();
    let fps_limit = controller.cadence.limit();
    let previous_budget = controller.bitrate.current();
    let bitrate_turn = controller.bitrate.probing() || controller.cadence.can_probe_bitrate(now_ms);
    let budget_kbps = controller
        .bitrate
        .update(sample, now_ms, bitrate_turn, fps_limit);
    // Cadence can act at the floor only after the bitrate decision has settled
    // there. Upward probes spend either bitrate or frame rate headroom.
    controller.cadence.update(
        sample.received_frames,
        sample.lost_frames,
        was_at_floor && controller.bitrate.at_floor(),
        now_ms,
        rate_unresponsive != 0,
        was_at_minimum_budget && controller.bitrate.at_minimum_budget(),
        !controller.bitrate.probing() && budget_kbps >= previous_budget,
    );
    StreamTarget {
        budget_kbps,
        limit_fps: controller.cadence.limit(),
    }
}

mod frame_observer;
use frame_observer::{FrameDelta, FrameObserver};

/// The caller owns the initialized state on the receive thread.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_net_observe_frame(
    observer: *mut FrameObserver,
    stream: u32,
    frame_index: u32,
    complete: u32,
) -> FrameDelta {
    // SAFETY: the caller provides a live, exclusively accessed C-layout state.
    unsafe { &mut *observer }.observe(stream, frame_index, complete != 0)
}
