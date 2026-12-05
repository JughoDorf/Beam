use crate::capture_lifecycle::{READY, REOPENING, STOPPED};
use beam_netcore::FrameAdmission;
use std::{ffi::c_void, thread, time::Duration};

const CLOCK_UNSET: i64 = i64::MIN;
const NS_PER_SECOND: i64 = 1_000_000_000;

#[repr(C)]
struct Options {
    minimum_fps: f64,
    rate_millihertz: i32,
    input_only: bool,
}

#[repr(C)]
#[derive(Default)]
struct State {
    limit_fps: i32,
    phase: u8,
    shutdown: bool,
    running: bool,
    narrow_recovery: bool,
}

#[repr(C)]
#[derive(Default)]
struct Counters {
    captured: u64,
    encoded: u64,
    timing_filtered: u64,
    network_filtered: u64,
}

#[repr(C)]
struct Operations {
    now: unsafe extern "C" fn(*mut c_void) -> i64,
    load_dummy: unsafe extern "C" fn(*mut c_void) -> bool,
    state: unsafe extern "C" fn(*mut c_void, &mut State),
    recovery: unsafe extern "C" fn(*mut c_void) -> i32,
    image_ready: unsafe extern "C" fn(*mut c_void) -> bool,
    read_image: unsafe extern "C" fn(*mut c_void, i64, &mut i64) -> i32,
    finish_image: unsafe extern "C" fn(*mut c_void, bool) -> bool,
    encode: unsafe extern "C" fn(*mut c_void, i32, i64) -> bool,
    submitted_idr: unsafe extern "C" fn(*mut c_void),
    request_normal: unsafe extern "C" fn(*mut c_void),
    report: unsafe extern "C" fn(*mut c_void, &Counters, f64, i32),
}

struct Loop<'a> {
    context: *mut c_void,
    ops: &'a Operations,
    admission: FrameAdmission,
}

impl Loop<'_> {
    fn now(&self) -> i64 {
        unsafe { (self.ops.now)(self.context) }
    }

    fn state(&self) -> State {
        let mut state = State::default();
        unsafe { (self.ops.state)(self.context, &mut state) };
        state
    }

    fn wait_for_slot(&mut self, limit: i32) -> i64 {
        let time = if limit > 0 {
            self.now().max(0) as u64
        } else {
            0
        };
        self.admission.wait_ns(time, limit) as i64
    }

    fn encode(&self, frame: &mut i32, timestamp: i64) -> bool {
        let index = *frame;
        *frame = frame.wrapping_add(1);
        unsafe { (self.ops.encode)(self.context, index, timestamp) }
    }

    fn run(&mut self, options: &Options, frame: &mut i32) -> bool {
        if options.rate_millihertz <= 0 || !unsafe { (self.ops.load_dummy)(self.context) } {
            return false;
        }
        if options.input_only {
            if !self.encode(frame, self.now()) {
                return false;
            }
            loop {
                let state = self.state();
                if state.shutdown || !state.running || state.phase != READY {
                    return true;
                }
                thread::sleep(Duration::from_millis(300));
            }
        }

        let minimum_millihertz = if options.minimum_fps > 0.0 {
            options.minimum_fps * 1000.0
        } else {
            f64::from((options.rate_millihertz / 5).max(10_000))
        };
        let capture_wait = ((NS_PER_SECOND * 1000) as f64 / minimum_millihertz) as i64;
        let interval = NS_PER_SECOND * 1000 / i64::from(options.rate_millihertz);
        let variation = interval / 4;
        let mut next_timestamp = 0i64;
        let mut window_start = self.now();
        let mut last_encoded = window_start;
        let mut counters = Counters::default();

        loop {
            let state = self.state();
            if state.shutdown
                || !state.running
                || state.phase == STOPPED
                || (state.phase == REOPENING && *frame > 1)
            {
                return true;
            }
            let limit = state.limit_fps;
            let idr = match unsafe { (self.ops.recovery)(self.context) } {
                0 => false,
                1 => true,
                _ => return false,
            };
            let mut idr_wait = if idr && limit > 0 {
                self.wait_for_slot(limit)
            } else {
                0
            };
            if idr && state.narrow_recovery {
                // Prefer a new capture on a narrow link, with a timed fallback
                // to the last surface if the desktop is idle.
                idr_wait = idr_wait.max(
                    last_encoded
                        .saturating_add(interval)
                        .saturating_sub(self.now()),
                );
            }

            let mut timestamp = CLOCK_UNSET;
            if !idr || idr_wait > 0 || unsafe { (self.ops.image_ready)(self.context) } {
                let delay = if idr_wait > 0 { idr_wait } else { capture_wait };
                match unsafe { (self.ops.read_image)(self.context, delay, &mut timestamp) } {
                    0 => {}
                    1 => {
                        counters.captured += 1;
                        if limit > 0 && self.wait_for_slot(limit) > 0 {
                            counters.network_filtered += 1;
                            unsafe { (self.ops.finish_image)(self.context, false) };
                            continue;
                        }
                        let time_diff = timestamp.saturating_sub(next_timestamp);
                        if time_diff < -variation {
                            counters.timing_filtered += 1;
                            unsafe { (self.ops.finish_image)(self.context, false) };
                            continue;
                        }
                        if !unsafe { (self.ops.finish_image)(self.context, true) } {
                            return false;
                        }
                        if time_diff < variation {
                            timestamp = next_timestamp;
                        }
                        next_timestamp = timestamp.saturating_add(interval);
                    }
                    2 => return true,
                    _ => return false,
                }
            }

            // Cadence also applies to a repeat of the last surface. A queued
            // IDR is acknowledged only after the encoder accepts the frame.
            if self.wait_for_slot(limit) > 0 {
                continue;
            }
            let began = if limit > 0 {
                self.now().max(0) as u64
            } else {
                0
            };
            if !self.encode(frame, timestamp) {
                return false;
            }
            if idr {
                unsafe { (self.ops.submitted_idr)(self.context) };
            }
            self.admission.sent(began);
            counters.encoded += 1;
            let now = self.now();
            last_encoded = now;
            let elapsed = now.saturating_sub(window_start);
            if elapsed >= 5 * NS_PER_SECOND {
                unsafe {
                    (self.ops.report)(
                        self.context,
                        &counters,
                        elapsed as f64 / NS_PER_SECOND as f64,
                        limit,
                    )
                };
                window_start = now;
                counters = Counters::default();
            }
            unsafe { (self.ops.request_normal)(self.context) };
        }
    }
}

/// All operations execute synchronously on the encoder owner thread. The
/// native caller keeps the context and frame counter alive through this call.
#[unsafe(no_mangle)]
extern "C" fn beam_encode_loop_run(
    context: *mut c_void,
    ops: &Operations,
    options: &Options,
    frame: &mut i32,
) -> bool {
    Loop {
        context,
        ops,
        admission: FrameAdmission::default(),
    }
    .run(options, frame)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{collections::VecDeque, ptr};

    const START: i64 = 10 * NS_PER_SECOND;
    const OPTIONS: Options = Options {
        minimum_fps: 0.0,
        rate_millihertz: 60_000,
        input_only: false,
    };

    struct Driver {
        now: i64,
        frames: VecDeque<(i64, Option<i64>)>,
        limits: i32,
        wants_idr: bool,
        fail_encode: bool,
        reads: Vec<i64>,
        converted: Vec<bool>,
        encoded: Vec<(i32, i64)>,
        submitted: usize,
    }

    impl Driver {
        fn new(frames: &[(i64, Option<i64>)]) -> Self {
            Self {
                now: START,
                frames: VecDeque::from(frames.to_vec()),
                limits: 0,
                wants_idr: false,
                fail_encode: false,
                reads: Vec::new(),
                converted: Vec::new(),
                encoded: Vec::new(),
                submitted: 0,
            }
        }

        fn run(&mut self, frame: &mut i32) -> bool {
            beam_encode_loop_run(ptr::from_mut(self).cast(), &OPS, &OPTIONS, frame)
        }
    }

    unsafe fn driver(context: *mut c_void) -> &'static mut Driver {
        unsafe { &mut *context.cast() }
    }

    unsafe extern "C" fn now(context: *mut c_void) -> i64 {
        unsafe { driver(context) }.now
    }

    unsafe extern "C" fn load_dummy(_: *mut c_void) -> bool {
        true
    }

    unsafe extern "C" fn state(context: *mut c_void, state: &mut State) {
        let driver = unsafe { driver(context) };
        state.running = true;
        state.phase = if driver.frames.is_empty() {
            REOPENING
        } else {
            READY
        };
        state.limit_fps = driver.limits;
        state.narrow_recovery = driver.limits > 0;
    }

    unsafe extern "C" fn recovery(context: *mut c_void) -> i32 {
        let driver = unsafe { driver(context) };
        i32::from(driver.wants_idr && !driver.encoded.is_empty() && driver.submitted == 0)
    }

    unsafe extern "C" fn image_ready(context: *mut c_void) -> bool {
        unsafe { driver(context) }
            .frames
            .front()
            .is_some_and(|(_, frame)| frame.is_some())
    }

    unsafe extern "C" fn read_image(context: *mut c_void, wait: i64, timestamp: &mut i64) -> i32 {
        let driver = unsafe { driver(context) };
        driver.reads.push(wait);
        let Some((now, frame)) = driver.frames.pop_front() else {
            return 2;
        };
        driver.now = now;
        if let Some(frame) = frame {
            *timestamp = frame;
            1
        } else {
            0
        }
    }

    unsafe extern "C" fn finish_image(context: *mut c_void, convert: bool) -> bool {
        unsafe { driver(context) }.converted.push(convert);
        true
    }

    unsafe extern "C" fn encode(context: *mut c_void, frame: i32, timestamp: i64) -> bool {
        let driver = unsafe { driver(context) };
        driver.encoded.push((frame, timestamp));
        !driver.fail_encode || driver.encoded.len() == 1
    }

    unsafe extern "C" fn submitted_idr(context: *mut c_void) {
        unsafe { driver(context) }.submitted += 1;
    }

    unsafe extern "C" fn normal(_: *mut c_void) {}
    unsafe extern "C" fn report(_: *mut c_void, _: &Counters, _: f64, _: i32) {}

    const OPS: Operations = Operations {
        now,
        load_dummy,
        state,
        recovery,
        image_ready,
        read_image,
        finish_image,
        encode,
        submitted_idr,
        request_normal: normal,
        report,
    };

    #[test]
    fn preserves_frame_sequence_across_reopen_and_smooths_capture_timestamps() {
        let mut driver = Driver::new(&[
            (START, Some(START)),
            (START + 2_000_000, Some(START + 2_000_000)),
            (START + 15_000_000, Some(START + 15_000_000)),
            (START + 110_000_000, None),
        ]);
        let mut next = 11;
        assert!(driver.run(&mut next));
        assert_eq!(next, 14);
        assert_eq!(driver.converted, [true, false, true]);
        assert_eq!(
            driver.encoded,
            [(11, START), (12, START + 16_666_666), (13, CLOCK_UNSET)]
        );
    }

    #[test]
    fn retains_a_deferred_idr_until_the_network_slot_and_encoder_accept_it() {
        for fail in [false, true] {
            let mut driver = Driver::new(&[
                (START, Some(START)),
                (START + 1_000_000, Some(START + 1_000_000)),
                (START + 25_000_000, None),
            ]);
            driver.limits = 30;
            driver.wants_idr = true;
            driver.fail_encode = fail;
            assert_eq!(driver.run(&mut 1), !fail);
            assert_eq!(driver.converted, [true, false]);
            assert_eq!(&driver.reads[1..], [25_000_000, 24_000_000]);
            assert_eq!(driver.encoded[1], (2, CLOCK_UNSET));
            assert_eq!(driver.submitted, usize::from(!fail));
        }
    }
}
