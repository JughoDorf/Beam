//! Beam's Windows network policy and receive-side frame accounting.
#![deny(unsafe_op_in_unsafe_fn)]

mod policy;

use policy::{Controller, Sample};

#[unsafe(no_mangle)]
extern "C" fn beam_net_controller_new(
    ceiling_kbps: i32,
    fps: i32,
    quality_guard: u32,
) -> *mut Controller {
    Box::into_raw(Box::new(Controller::new(
        ceiling_kbps,
        fps,
        quality_guard != 0,
    )))
}

/// The pointer was returned by beam_net_controller_new and is released once.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_net_controller_free(controller: *mut Controller) {
    // SAFETY: the caller is returning exclusive ownership of the allocation.
    drop(unsafe { Box::from_raw(controller) });
}

/// The caller owns a live controller and serializes updates.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_net_controller_update(
    controller: *mut Controller,
    sample: Sample,
    now_ms: u64,
    allow_recovery: u32,
) -> i32 {
    // SAFETY: the caller holds exclusive access for this update.
    unsafe { &mut *controller }.update(sample, now_ms, allow_recovery != 0)
}

#[repr(C)]
#[derive(Default)]
struct FrameObserver {
    stream: u32,
    last_frame: u32,
    have_frame: u32,
    complete_frame: u32,
}

#[repr(C)]
#[derive(Default)]
struct FrameDelta {
    new_frame: u32,
    received: u32,
    lost: u32,
}

impl FrameObserver {
    fn observe(&mut self, stream: u32, frame_index: u32, complete: bool) -> FrameDelta {
        if self.stream != stream {
            self.stream = stream;
            self.have_frame = 0;
        }
        let same_frame = self.have_frame != 0 && frame_index == self.last_frame;
        if complete {
            if same_frame {
                self.complete_frame = 1;
            }
            return FrameDelta::default();
        }
        if same_frame {
            return FrameDelta::default();
        }

        let delta = frame_index.wrapping_sub(self.last_frame);
        let mut result = FrameDelta {
            new_frame: 1,
            ..FrameDelta::default()
        };
        if self.have_frame != 0 && delta <= 100_000 {
            result.received = self.complete_frame;
            result.lost = delta - result.received;
        }
        self.last_frame = frame_index;
        self.have_frame = 1;
        self.complete_frame = 0;
        result
    }
}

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
