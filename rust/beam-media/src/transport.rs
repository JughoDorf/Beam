use std::{
    ffi::{c_char, c_void},
    sync::{
        Condvar, Mutex, RwLock,
        atomic::{AtomicBool, AtomicI32, Ordering},
    },
    thread,
    time::{Duration, Instant},
};

use super::Connection;

#[derive(Clone, Copy)]
enum Phase {
    Idle,
    Starting,
    Running { desktop: bool, gamepad: bool },
}

struct State {
    phase: Phase,
    cancelled: bool,
    startup: StartupTimings,
}

#[derive(Clone, Copy)]
pub struct StartupTimings {
    micros_plus_one: [u32; STAGES.len()],
}

impl StartupTimings {
    const EMPTY: Self = Self {
        micros_plus_one: [0; STAGES.len()],
    };

    pub fn stages(&self) -> impl Iterator<Item = (&'static str, Duration)> + '_ {
        STAGES
            .iter()
            .zip(&self.micros_plus_one)
            .filter_map(|(stage, &elapsed)| {
                let elapsed = Duration::from_micros(u64::from(elapsed.checked_sub(1)?));
                Some((stage.name, elapsed))
            })
    }
}

static STATE: RwLock<State> = RwLock::new(State {
    phase: Phase::Idle,
    cancelled: false,
    startup: StartupTimings::EMPTY,
});
static FAILED_STAGE: AtomicI32 = AtomicI32::new(0);
static TERMINATION: AtomicI32 = AtomicI32::new(i32::MAX);
static INTERRUPTED: AtomicBool = AtomicBool::new(false);
static RETRY_WAIT: (Mutex<()>, Condvar) = (Mutex::new(()), Condvar::new());

unsafe extern "C" {
    fn beam_native_prepare(request: &Connection, decoder: *mut c_void) -> i32;
    fn beam_connection_clear();
    fn beam_connection_resolve(test_port: i32) -> i32;
    fn beam_connection_configure_route() -> i32;
    fn beam_connection_rtsp(url: *const c_char, codec_modes: i32) -> i32;
    static RtspPortNumber: u16;
    fn initializePlatform() -> i32;
    fn cleanupPlatform();
    fn initializeControlStream() -> i32;
    fn destroyControlStream();
    fn stopControlStream() -> i32;
    fn LiSendMouseMoveEvent(dx: i16, dy: i16) -> i32;
}

struct Stage {
    name: &'static str,
    begin: fn(&Connection, *mut c_void) -> i32,
    undo: Option<unsafe extern "C" fn()>,
}

// Stage positions correspond to the existing Moonlight diagnostic numbers (1–11).
const STAGES: [Stage; 11] = [
    Stage {
        name: "platform initialization",
        begin: |_, _| unsafe { initializePlatform() },
        undo: Some(cleanupPlatform),
    },
    Stage {
        name: "name resolution",
        begin: |_, _| resolve(),
        undo: None,
    },
    Stage {
        name: "audio stream initialization",
        begin: |_, _| {
            super::audio_stream::initialize();
            0
        },
        undo: Some(super::audio_stream::destroy),
    },
    Stage {
        name: "RTSP handshake",
        begin: |request, _| unsafe { beam_connection_rtsp(request.rtsp_url, request.codec_modes) },
        undo: None,
    },
    Stage {
        name: "control stream initialization",
        begin: |_, _| unsafe { initializeControlStream() },
        undo: Some(destroyControlStream),
    },
    Stage {
        name: "video stream initialization",
        begin: |_, _| {
            super::video_stream::initialize();
            0
        },
        undo: None,
    },
    Stage {
        name: "input stream initialization",
        begin: |_, _| super::input_send::initialize(),
        undo: None,
    },
    Stage {
        name: "control stream establishment",
        begin: |request, _| start_control(request),
        undo: Some(stop_control),
    },
    Stage {
        name: "video stream establishment",
        begin: super::video_stream::start,
        undo: Some(super::video_stream::stop),
    },
    Stage {
        name: "audio stream establishment",
        begin: |request, _| super::audio_stream::start(request),
        undo: Some(super::audio_stream::stop),
    },
    Stage {
        name: "input stream establishment",
        begin: |request, _| super::input_send::start(request),
        undo: Some(stop_input),
    },
];

extern "C" fn stop_control() {
    super::control_recovery::stop();
    super::control_tcp::beam_control_tcp_close();
    super::control_receive::stop();
    unsafe { stopControlStream() };
    super::control_feedback::stop(true);
}

fn start_control(request: &Connection) -> i32 {
    let result = super::control_feedback::start();
    if result != 0 {
        return result;
    }
    let result = super::control_receive::open();
    if result != 0 {
        super::control_feedback::stop(false);
        return result;
    }
    let result = super::control_receive::start(request);
    let result = if result == 0 {
        super::control_recovery::start()
    } else {
        result
    };
    if result != 0 {
        interrupt();
        stop_control();
    }
    result
}

extern "C" fn stop_input() {
    super::input_send::stop();
}

fn resolve() -> i32 {
    const DEFAULT_RTSP: i32 = 48010;
    let rtsp = i32::from(unsafe { RtspPortNumber });
    let mut result = -1;
    if rtsp == DEFAULT_RTSP {
        for port in [47984, 47989, DEFAULT_RTSP] {
            if beam_connection_interrupted() {
                return -1;
            }
            result = unsafe { beam_connection_resolve(port) };
            if result == 0 {
                break;
            }
        }
    } else {
        result = unsafe { beam_connection_resolve(rtsp) };
        if result != 0 {
            // Hosts using nonstandard ports can still be opening the RTSP listener.
            let wait = RETRY_WAIT
                .0
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            let (wait, _) = RETRY_WAIT
                .1
                .wait_timeout_while(wait, Duration::from_secs(1), |_| {
                    !beam_connection_interrupted()
                })
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            drop(wait);
            if !beam_connection_interrupted() {
                result = unsafe { beam_connection_resolve(rtsp) };
            }
        }
    }
    if beam_connection_interrupted() {
        return -1;
    }
    if result == 0 {
        unsafe { beam_connection_configure_route() }
    } else {
        result
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_connection_interrupted() -> bool {
    INTERRUPTED.load(Ordering::Acquire)
}

#[unsafe(export_name = "LiInterruptConnection")]
pub(super) extern "C" fn interrupt() {
    let _wait = RETRY_WAIT
        .0
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    INTERRUPTED.store(true, Ordering::Release);
    RETRY_WAIT.1.notify_all();
}

pub(super) struct ActiveConnection {
    completed: usize,
}

impl Drop for ActiveConnection {
    fn drop(&mut self) {
        // Block new input and RTT reads before joining native stream workers.
        STATE
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .phase = Phase::Idle;
        interrupt();
        for stage in STAGES[..self.completed].iter().rev() {
            if let Some(undo) = stage.undo {
                unsafe { undo() };
            }
        }
        unsafe { beam_connection_clear() };
    }
}

pub(super) fn reset() {
    super::packet_crypto::reset();
    super::network_observation::reset();
    super::control_recovery::reset();
    super::control_receive::reset();
    *STATE
        .write()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = State {
        phase: Phase::Idle,
        cancelled: false,
        startup: StartupTimings::EMPTY,
    };
    FAILED_STAGE.store(0, Ordering::Release);
    TERMINATION.store(i32::MAX, Ordering::Release);
    INTERRUPTED.store(false, Ordering::Release);
}

/// The decoder and all C strings in `request` must remain valid through stop.
pub(super) unsafe fn connect(
    request: &Connection,
    decoder: *mut c_void,
    wake_display: bool,
) -> Result<ActiveConnection, i32> {
    {
        let mut state = STATE
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if state.cancelled {
            return Err(-1);
        }
        state.phase = Phase::Starting;
    }
    let mut connection = ActiveConnection { completed: 0 };
    let configured = unsafe { beam_native_prepare(request, decoder) };
    if configured != 0 {
        return Err(configured);
    }
    for (index, stage) in STAGES.iter().enumerate() {
        let began = Instant::now();
        if beam_connection_interrupted() {
            FAILED_STAGE.store(index as i32 + 1, Ordering::Release);
            return Err(-1);
        }
        let result = (stage.begin)(request, decoder);
        let elapsed = u32::try_from(began.elapsed().as_micros())
            .unwrap_or(u32::MAX)
            .saturating_add(1);
        STATE
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .startup
            .micros_plus_one[index] = elapsed;
        if result != 0 {
            FAILED_STAGE.store(index as i32 + 1, Ordering::Release);
            return Err(result);
        }
        connection.completed += 1;
        let terminated = termination();
        if terminated != i32::MAX {
            FAILED_STAGE.store(index as i32 + 1, Ordering::Release);
            return Err(terminated);
        }
    }
    if wake_display && request.desktop_control != 0 && !beam_connection_interrupted() {
        // Preserve the display wake-up used by GameStream for interactive sessions.
        unsafe { LiSendMouseMoveEvent(1, 1) };
        thread::sleep(Duration::from_millis(10));
        unsafe { LiSendMouseMoveEvent(-1, -1) };
        thread::sleep(Duration::from_millis(10));
    }
    if beam_connection_interrupted() {
        return Err(-1);
    }
    let mut state = STATE
        .write()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if state.cancelled || beam_connection_interrupted() {
        return Err(-1);
    }
    let terminated = termination();
    if terminated != i32::MAX {
        FAILED_STAGE.store(STAGES.len() as i32, Ordering::Release);
        return Err(terminated);
    }
    state.phase = Phase::Running {
        desktop: request.desktop_control != 0,
        gamepad: request.gamepad != 0,
    };
    Ok(connection)
}

pub(super) fn cancelled() -> bool {
    STATE
        .read()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .cancelled
}

#[cfg(any(feature = "windows-viewer", target_os = "android"))]
pub(super) fn cancel() {
    let mut state = STATE
        .write()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    state.cancelled = true;
    match state.phase {
        Phase::Idle => {}
        Phase::Starting => interrupt(),
        Phase::Running { .. } => super::video_packet::wake(),
    }
}

pub(super) fn failed_stage() -> i32 {
    FAILED_STAGE.load(Ordering::Acquire)
}

pub(super) fn startup_timings() -> StartupTimings {
    STATE
        .read()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .startup
}

pub(super) fn termination() -> i32 {
    TERMINATION.load(Ordering::Acquire)
}

pub(super) fn running_rtt() -> Option<(u32, u32)> {
    // Stop takes the write lock before the native ENet objects are destroyed.
    let state = STATE
        .read()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if matches!(state.phase, Phase::Running { .. }) && !state.cancelled && termination() == i32::MAX
    {
        super::control_receive::recent_rtt()
    } else {
        None
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_transport_terminated(error: i32) {
    let state = STATE
        .read()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if matches!(state.phase, Phase::Idle) || beam_connection_interrupted() {
        return;
    }
    // The session owner stops the workers. A reporting worker never joins
    // itself and cannot leave a detached callback behind for the next session.
    if TERMINATION
        .compare_exchange(i32::MAX, error, Ordering::AcqRel, Ordering::Acquire)
        .is_ok()
        && matches!(state.phase, Phase::Running { .. })
    {
        super::video_packet::wake();
    }
}

#[cfg(any(feature = "windows-viewer", target_os = "android"))]
pub(super) fn send(gamepad: bool, enqueue: impl FnOnce() -> i32) -> bool {
    // Keep the queue alive until the enqueue returns. Stop takes the write lock
    // and marks the connection idle before calling into Moonlight.
    let state = STATE
        .read()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let Phase::Running {
        desktop,
        gamepad: pad,
    } = state.phase
    else {
        return false;
    };
    let allowed = if gamepad { pad } else { desktop };
    allowed && !state.cancelled && termination() == i32::MAX && enqueue() == 0
}
