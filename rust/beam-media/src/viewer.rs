use std::{
    ffi::{CStr, CString, c_char, c_void},
    io::{Error, Result},
    panic::{AssertUnwindSafe, catch_unwind},
    ptr::{self, NonNull},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
    },
    thread,
    time::{Duration, Instant},
};

pub use crate::audio::AudioStats;
pub use crate::input_send::InputQueueStats;
use crate::{Decoder, Frame, Metrics, StreamRequest, audio, transport};

mod drawing;
pub(super) mod gamepad;
mod input;
mod overlay;
mod pip;
mod preview;
mod recovery;
mod toast;
use toast::{Toasts, Tone};
pub(crate) mod telemetry;
pub use drawing::{Brush, DrawingCommand};
use gamepad::Gamepads;
use input::{Event, Input, Packet};
pub use overlay::OverlaySettings;
use overlay::{Action, Overlay};
pub use pip::{DesktopPoint, PreviewAction};
pub use preview::{PREVIEW_BYTES, PREVIEW_HEIGHT, PREVIEW_WIDTH, run_preview};
use recovery::Cause;
pub use recovery::RecoveryStats;
use telemetry::{DisplayTiming, FrameTiming, Histogram, ProcessSampler, WorkerTelemetry};
pub use telemetry::{Percentile, ProcessUsage, SessionTelemetry};

const CLOSE: i32 = 1;
const REDRAW: i32 = 2;
const FULLSCREEN: i32 = 4;
const MODE_CHANGED: i32 = 8;
const DETACH_DISPLAY: i32 = 16;
const GAMEPAD: i32 = 32;
const DEVICE_RESET: i32 = 128;
const DEVICE_FAILED: i32 = 1 << 12;
const INPUT_FAILED: i32 = 1 << 13;
const _: () = assert!((DEVICE_RESET | DEVICE_FAILED) & DISPLAY_MASK == 0);
const DISPLAY_SHIFT: u32 = 8;
const DISPLAY_MASK: i32 = 0xf << DISPLAY_SHIFT;
const DISPLAY_ACTION: i32 = DISPLAY_MASK | DETACH_DISPLAY;
const MAX_EVENTS: usize = 64;
const EVENT_BUDGET: Duration = Duration::from_millis(2);
const IDLE_WAIT_MS: i32 = 250;
const ANIMATION_WAIT_MS: i32 = 16;
const SDL_INIT_AUDIO: u32 = 0x10;
const SDL_INIT_VIDEO: u32 = 0x20;

unsafe extern "C" {
    fn SDL_SetMainReady();
    fn SDL_SetHint(name: *const c_char, value: *const c_char) -> bool;
    fn SDL_Init(flags: u32) -> bool;
    fn SDL_Quit();
    fn beam_window_create(
        title: *const c_char,
        width: i32,
        height: i32,
        gamepad: bool,
        fullscreen: bool,
    ) -> *mut c_void;
    fn beam_window_enable_d3d11(window: *mut c_void, decoder: *mut c_void) -> bool;
    fn beam_window_free(window: *mut c_void);
    fn beam_window_renderer(window: *const c_void) -> *const c_char;
    fn beam_window_show(window: *mut c_void) -> bool;
    fn beam_window_drop_area(window: *mut c_void, x: i32, y: i32, out: &mut [i32; 6]) -> bool;
    fn beam_window_place(window: *mut c_void, x: i32, y: i32, width: i32, height: i32);
    fn beam_window_focused(window: *const c_void) -> bool;
    fn beam_window_minimized(window: *const c_void) -> bool;
    fn beam_window_grab(window: *mut c_void, keyboard: bool, mouse: bool);
    fn beam_window_relative_mouse(window: *mut c_void, capture: bool) -> bool;
    fn beam_window_drawing_position(window: *mut c_void, input: &mut Event);
    fn beam_window_drawing_cursor(window: *mut c_void, drawing: bool);
    fn beam_window_pip_cursor(window: *mut c_void, cursor: u8);
    fn beam_window_title(window: *mut c_void, title: *const c_char);
    fn beam_window_fullscreen(window: *mut c_void) -> bool;
    fn beam_window_is_fullscreen(window: *const c_void) -> bool;
    fn beam_window_overlay_metrics(window: *const c_void, output: &mut [f32; 2]) -> bool;
    fn beam_window_overlay_renders(window: *const c_void) -> u32;
    fn beam_window_stretch(window: *mut c_void, stretch: bool) -> bool;
    fn beam_window_wake_event(window: *const c_void) -> u32;
    fn beam_window_wake(event: u32);
    fn beam_window_event(window: *mut c_void, timeout_ms: i32, output: &mut WindowEvent) -> bool;
    fn beam_window_draw(window: *mut c_void, frame: *const c_void) -> i32;
    fn beam_window_device_error(window: *const c_void) -> i32;
    fn beam_window_geometry(window: *const c_void, output: &mut [u32; 9]);
}

pub struct Window {
    handle: NonNull<c_void>,
    title: CString,
    gamepad: bool,
    full_capture: bool,
    hardware: bool,
    _sdl: SdlRuntime,
}

pub struct WindowOptions {
    pub audio: bool,
    pub gamepad: bool,
    pub full_capture: bool,
    pub fullscreen: bool,
    pub hardware: bool,
    pub initial_size: (i32, i32),
}

struct SdlRuntime;

impl SdlRuntime {
    fn start(audio: bool, hardware: bool) -> Result<Self> {
        unsafe {
            SDL_SetMainReady();
            if hardware {
                SDL_SetHint(c"SDL_RENDER_DIRECT3D_THREADSAFE".as_ptr(), c"1".as_ptr());
            }
        }
        let flags = SDL_INIT_VIDEO | if audio { SDL_INIT_AUDIO } else { 0 };
        let runtime = Self;
        if unsafe { SDL_Init(flags) } {
            Ok(runtime)
        } else {
            Err(window_error())
        }
    }
}

impl Drop for SdlRuntime {
    fn drop(&mut self) {
        unsafe { SDL_Quit() }
    }
}

pub struct Presentation {
    pub renderer: String,
    pub overlay_gpu_updates: u32,
    pub presented: u64,
    pub superseded: u64,
    pub preview_frames: u64,
    pub first_presented: Option<Duration>,
    pub metrics: Option<Metrics>,
    pub telemetry: SessionTelemetry,
    pub ended_with_error: Option<Error>,
    pub graphics_hresult: Option<i32>,
    pub recovery: RecoveryStats,
    pub audio: Option<AudioStats>,
    pub input_queue_p95: Option<Percentile>,
    pub input_queue: InputQueueStats,
    pub input_to_transport_p95: Option<Percentile>,
    pub geometry: WindowGeometry,
}

#[derive(Clone, Copy)]
pub struct WindowGeometry {
    pub client_width: Option<u32>,
    pub client_height: Option<u32>,
    pub dpi_scale: Option<f64>,
    pub swapchain_width: Option<u32>,
    pub swapchain_height: Option<u32>,
    pub viewport_width: Option<u32>,
    pub viewport_height: Option<u32>,
    pub presentation_width: Option<u32>,
    pub presentation_height: Option<u32>,
}

impl WindowGeometry {
    fn read(window: *const c_void) -> Self {
        let mut values = [0; 9];
        unsafe { beam_window_geometry(window, &mut values) };
        Self::from_native(values)
    }

    fn from_native(values: [u32; 9]) -> Self {
        let [
            width,
            height,
            dpi,
            swap_width,
            swap_height,
            view_width,
            view_height,
            presentation_width,
            presentation_height,
        ] = values.map(|value| (value > 0).then_some(value));
        Self {
            client_width: width,
            client_height: height,
            dpi_scale: dpi.map(|dpi| f64::from(dpi) / 96.0),
            swapchain_width: swap_width,
            swapchain_height: swap_height,
            viewport_width: view_width,
            viewport_height: view_height,
            presentation_width,
            presentation_height,
        }
    }
}

#[cfg(test)]
mod geometry_tests {
    use super::WindowGeometry;

    #[test]
    fn reports_physical_buffer_and_viewport_sizes_at_windows_dpi_scales() {
        for (dpi, scale) in [(120, 1.25), (144, 1.5), (192, 2.0)] {
            let geometry =
                WindowGeometry::from_native([1920, 1080, dpi, 1920, 1080, 1920, 1080, 1920, 1080]);
            assert_eq!(geometry.dpi_scale, Some(scale));
            assert_eq!(geometry.client_width, geometry.swapchain_width);
            assert_eq!(geometry.client_height, geometry.swapchain_height);
            assert_eq!(geometry.viewport_width, Some(1920));
            assert_eq!(geometry.viewport_height, Some(1080));
        }
    }
}

/// Wakes the presentation loop from a background task. A wake after the window
/// closes is ignored, including from auxiliary video and HTTPS workers.
#[derive(Clone)]
pub struct SessionWake {
    event: Arc<Mutex<Option<u32>>>,
}

impl SessionWake {
    pub fn notify(&self) {
        let active = self
            .event
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if let Some(event) = *active {
            unsafe { beam_window_wake(event) };
        }
    }
}

struct WakeGuard(SessionWake);

impl Drop for WakeGuard {
    fn drop(&mut self) {
        *self
            .0
            .event
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = None;
    }
}

pub trait SessionUi {
    fn select_display(&mut self, number: u8, separate_window: bool) -> Option<String>;
    fn poll(&mut self) -> Option<String>;
    fn set_wake(&mut self, _wake: SessionWake) {}
    fn should_close(&self) -> bool {
        false
    }
    fn wait_for_video(&self) -> bool {
        false
    }
    fn overlay_enabled(&self) -> bool {
        !self.wait_for_video()
    }
    fn first_frame_presented(&mut self) {}
    fn clipboard_context(&mut self, _enabled: bool, _focused: bool) {}
    fn before_window_shown(&mut self) -> std::io::Result<()> {
        Ok(())
    }
    fn displays(&self) -> Vec<u8> {
        Vec::new()
    }
    fn independent(&self) -> bool {
        false
    }
    fn allow_external_windows(&self) -> bool {
        true
    }
    fn save_overlay(&self, _settings: OverlaySettings) {}
    fn preview(&mut self, _action: PreviewAction) -> Option<String> {
        None
    }
    fn preview_frame(&mut self, _buffer: &mut Vec<u8>) -> (bool, bool) {
        (false, false)
    }
    fn start_preview(&mut self) -> Option<String> {
        None
    }
    fn drawing_allowed(&self) -> bool {
        false
    }
    fn drawing(&mut self, _command: DrawingCommand) -> bool {
        false
    }
    fn stop_drawing(&mut self) {}
    fn adaptation(&self) -> Option<AdaptationStatus> {
        None
    }
    fn clipboard_notice(&mut self) -> Option<bool> {
        None
    }
    fn drawing_error(&mut self) -> Option<String> {
        None
    }
}

#[derive(Clone, Copy, Default)]
pub struct AdaptationStatus {
    pub active: bool,
    pub budget_kbps: u32,
    pub fps_limit: u32,
    pub fec_percent: Option<u32>,
}

struct SessionInput {
    input: Input,
    overlay: Overlay,
    pip: pip::Layout,
    drawing: drawing::Drawing,
}

#[derive(Default)]
struct RenderProgress {
    presented: u64,
    first_presented: Option<Duration>,
    preview_frames: u64,
    display: DisplayTiming,
}

#[derive(Default)]
struct Pending {
    frame: Option<(Frame, Option<FrameTiming>)>,
    size: (u32, u32),
    superseded: u64,
    stats: Option<LiveStats>,
}

#[derive(Clone, Copy)]
struct LiveStats {
    at: Instant,
    fps: f64,
    codec: crate::VideoCodec,
    mbps: f64,
    decode_ms: f64,
    hardware: bool,
    size: (u32, u32),
    gaps: u64,
    rtt: Option<(u32, u32)>,
    packets: (u64, u64, u64),
    poor: bool,
    telemetry: WorkerTelemetry,
}

impl LiveStats {
    fn sample(
        at: Instant,
        seconds: f64,
        current: &Metrics,
        previous: &Metrics,
        rtt: Option<(u32, u32)>,
        telemetry: WorkerTelemetry,
        packets: (u64, u64, u64),
        poor: bool,
    ) -> Self {
        let frames = current.received.saturating_sub(previous.received);
        Self {
            at,
            fps: current.decoded.saturating_sub(previous.decoded) as f64 / seconds,
            codec: current.codec,
            mbps: current.bytes.saturating_sub(previous.bytes) as f64 * 0.000_008 / seconds,
            decode_ms: current.decode_us.saturating_sub(previous.decode_us) as f64
                / frames.max(1) as f64
                / 1000.0,
            hardware: current.last_frame_hardware,
            size: current.size,
            gaps: current.gaps.saturating_sub(previous.gaps),
            rtt,
            packets,
            poor,
            telemetry,
        }
    }

    fn lines(
        self,
        display: SessionTelemetry,
        displayed: Option<f64>,
        superseded: u64,
        adaptation: Option<AdaptationStatus>,
    ) -> [String; 8] {
        let p95 = |value: Option<Percentile>| {
            value.map_or_else(|| "—".into(), |value| format!("{value} мс"))
        };
        let (expected, lost, recovered) = self.packets;
        let fec = if expected == 0 {
            "Потери до / после FEC: —".into()
        } else {
            let percent = |packets| packets as f64 * 100.0 / expected as f64;
            format!(
                "Потери FEC: {:.2}% → {:.2}%",
                percent(lost),
                percent(lost.saturating_sub(recovered))
            )
        };
        let abr = adaptation.map_or_else(
            || "ABR · нет данных".into(),
            |abr| {
                let state = if abr.active {
                    "активен"
                } else {
                    "наблюдает"
                };
                let mut line = format!(
                    "ABR {state} · {:.1} Мбит/с",
                    abr.budget_kbps as f64 / 1000.0
                );
                if abr.fps_limit != 0 {
                    line.push_str(&format!(" · {} FPS", abr.fps_limit));
                }
                if let Some(percent) = abr.fec_percent {
                    line.push_str(&format!(" · FEC {percent}%"));
                }
                line
            },
        );
        [
            format!(
                "FPS {} · декод. {:.0} · {}",
                displayed.map_or_else(|| "—".into(), |value| format!("{value:.0}")),
                self.fps,
                self.codec.name()
            ),
            self.rtt
                .filter(|_| self.at.elapsed() < Duration::from_secs(3))
                .map_or_else(
                    || "RTT · нет свежего замера".into(),
                    |(rtt, spread)| format!("RTT {rtt} мс · разброс {spread} мс"),
                ),
            format!(
                "Видео {}×{} · {:.1} Мбит/с",
                self.size.0, self.size.1, self.mbps
            ),
            format!(
                "Декод. {} {:.1} мс · p95 {}",
                if self.hardware { "GPU" } else { "CPU" },
                self.decode_ms,
                p95(self.telemetry.decode_p95)
            ),
            format!(
                "Клиент p95 {} · RTT p95 {}",
                p95(display.packet_to_present_p95),
                p95(self.telemetry.rtt_p95)
            ),
            fec,
            abr,
            format!("Пропуски видео {} · заменено {superseded}", self.gaps),
        ]
    }
}

impl Window {
    pub fn new(title: CString, options: WindowOptions) -> Result<Self> {
        let sdl = SdlRuntime::start(options.audio, options.hardware)?;
        let window = unsafe {
            beam_window_create(
                title.as_ptr(),
                options.initial_size.0,
                options.initial_size.1,
                options.gamepad,
                options.fullscreen,
            )
        };
        let handle = NonNull::new(window).ok_or_else(window_error)?;
        Ok(Self {
            handle,
            title,
            gamepad: options.gamepad,
            full_capture: options.full_capture,
            hardware: options.hardware,
            _sdl: sdl,
        })
    }

    pub fn place_at_drop(&self, point: DesktopPoint) {
        let mut geometry = [0; 6];
        let window = self.handle.as_ptr();
        if unsafe { beam_window_drop_area(window, point.x, point.y, &mut geometry) }
            && let Some([x, y, width, height]) = pip::detached_bounds(point, geometry)
        {
            unsafe { beam_window_place(window, x, y, width, height) };
        }
    }

    pub fn run(
        self,
        mut decoder: Decoder,
        request: StreamRequest<'_>,
        duration: Option<Duration>,
        mut ui: Option<&mut dyn SessionUi>,
        overlay_settings: OverlaySettings,
        _profile_name: &str,
    ) -> Result<Presentation> {
        let client_audio = request.client_audio;
        let desktop_control = request.desktop_control;
        let start = Instant::now();
        let window = self.handle.as_ptr();
        if self.hardware {
            unsafe { beam_window_enable_d3d11(window, decoder.handle.as_ptr()) };
        }
        unsafe { beam_window_stretch(window, overlay_settings.stretch) };
        let wait_for_video = ui.as_deref().is_some_and(SessionUi::wait_for_video);
        if !wait_for_video && !unsafe { beam_window_show(window) } {
            return Err(window_error());
        }
        let mut input = Input::new(desktop_control, request.start_control, unsafe {
            beam_window_focused(window)
        });
        input.wants_relative = self.full_capture;
        input.exclusive = self.full_capture || overlay_settings.system_keys == Some(true);
        let drawing_allowed = ui.as_deref().is_some_and(SessionUi::drawing_allowed);
        let mut overlay = Overlay::new(
            overlay_settings,
            request.mode.width,
            request.mode.height,
            ui.as_deref().map_or_else(Vec::new, SessionUi::displays),
            ui.as_deref().is_some_and(SessionUi::independent),
            client_audio,
            if client_audio && !request.start_muted {
                100
            } else {
                0
            },
            desktop_control,
            input.enabled,
            ui.as_deref().is_none_or(SessionUi::overlay_enabled),
            drawing_allowed,
            format!(
                "Запрошено {:.1} Мбит/с",
                request.mode.bitrate_kbps as f64 / 1000.0
            ),
        );
        overlay.work_palette = !self.full_capture;
        overlay.allow_external_windows =
            ui.as_deref().is_none_or(SessionUi::allow_external_windows);
        let pip = pip::Layout::new(request.mode.width, request.mode.height);
        let mut state = SessionInput {
            input,
            overlay,
            pip,
            drawing: drawing::Drawing::new(drawing_allowed),
        };
        self.update_title(&state.input, None);
        let wake = unsafe { beam_window_wake_event(window) };
        let ui_wake = WakeGuard(SessionWake {
            event: Arc::new(Mutex::new(Some(wake))),
        });
        if let Some(ui) = ui.as_deref_mut() {
            ui.set_wake(ui_wake.0.clone());
        }
        let latest = Mutex::new(Pending::default());
        let software_requested = AtomicBool::new(false);
        let mut recovery = recovery::Recovery::default();
        let mut progress = RenderProgress::default();
        let (shown, (decoded, worker_telemetry, last_metrics)) =
            thread::scope(|scope| -> Result<_> {
                let decoder = &mut decoder;
                let slot = &latest;
                let software_requested = &software_requested;
                let worker = thread::Builder::new()
                    .name("Beam decoder".into())
                    .spawn_scoped(scope, move || {
                        let mut previous: Option<(Instant, Metrics)> = None;
                        let (mut decode, mut rtt_hist) =
                            (Histogram::default(), Histogram::default());
                        let mut sampler = ProcessSampler::new();
                        let mut last_metrics = None;
                        let mut prior = crate::NetworkObservation::default();
                        let mut publish = |frame, metrics: &Metrics| {
                            last_metrics = Some(*metrics);
                            decode.record(metrics.last_decode_call_us);
                            let now = Instant::now();
                            let mut stats = None;
                            match previous {
                                Some((at, old))
                                    if now.duration_since(at) >= Duration::from_secs(1) =>
                                {
                                    let rtt = transport::running_rtt();
                                    if let Some((ms, _)) = rtt {
                                        rtt_hist.record(u64::from(ms) * 1000);
                                    }
                                    let network = crate::network_observation();
                                    let packets = (
                                        network
                                            .packets_expected
                                            .saturating_sub(prior.packets_expected),
                                        network
                                            .packets_missing
                                            .saturating_sub(prior.packets_missing),
                                        network
                                            .packets_recovered
                                            .saturating_sub(prior.packets_recovered),
                                    );
                                    prior = network;
                                    let poor = network.poor
                                        || (packets.0 >= 40 && packets.1 * 100 >= packets.0 * 8);
                                    stats = Some(LiveStats::sample(
                                        now,
                                        now.duration_since(at).as_secs_f64(),
                                        metrics,
                                        &old,
                                        rtt,
                                        WorkerTelemetry {
                                            decode_p95: decode.p95(),
                                            rtt_p95: rtt_hist.p95(),
                                            usage: sampler.sample(false),
                                        },
                                        packets,
                                        poor,
                                    ));
                                    previous = Some((now, *metrics));
                                }
                                None => previous = Some((now, *metrics)),
                                _ => {}
                            }
                            let old = {
                                let mut pending = slot
                                    .lock()
                                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                                if stats.is_some() {
                                    pending.stats = stats;
                                }
                                pending.size = metrics.size;
                                let old = pending.frame.replace((frame, metrics.last_frame_timing));
                                pending.superseded += u64::from(old.is_some());
                                old
                            };
                            // An occupied slot already has a queued wake. Keep only
                            // the newest frame if the display is busy or minimized.
                            if old.is_none() {
                                unsafe { beam_window_wake(wake) }
                            }
                        };
                        let result = decoder.run_session(
                            request,
                            duration,
                            Some(&mut publish),
                            Some(software_requested),
                        );
                        unsafe { beam_window_wake(wake) }
                        let summary = WorkerTelemetry {
                            decode_p95: decode.p95(),
                            rtt_p95: rtt_hist.p95(),
                            usage: sampler.sample(true),
                        };
                        (result, summary, last_metrics)
                    })?;

                // The scoped decoder is waiting for packets. Convert a Rust UI
                // panic to an error before leaving the scope, so we can wake it.
                let shown = catch_unwind(AssertUnwindSafe(|| {
                    self.present_until_closed(
                        &latest,
                        start,
                        &mut state,
                        ui,
                        wait_for_video,
                        software_requested,
                        &mut recovery,
                        &mut progress,
                        || worker.is_finished(),
                    )
                }))
                .unwrap_or_else(|_| Err(Error::other("Сбой интерфейса видеосеанса Beam")));
                unsafe {
                    beam_window_grab(window, false, false);
                    beam_window_relative_mouse(window, false);
                }
                state.input.release_all(Packet::send);
                // beam_cancel may wake the receiver. The native guard serializes
                // that wake with queue teardown, and the window outlives the join.
                if !worker.is_finished() {
                    transport::cancel();
                }
                let result = worker
                    .join()
                    .map_err(|_| Error::other("Beam decoder thread panicked"))?;
                Ok((shown, result))
            })?;
        let RenderProgress {
            presented,
            first_presented,
            preview_frames,
            display,
        } = progress;
        let (closed_by_user, render_error) = match shown {
            Ok(closed) => (closed, None),
            Err(error) => (false, Some(error)),
        };
        let (metrics, ended_with_error) = match decoded {
            Ok(metrics) => (metrics, None),
            Err(_) if closed_by_user => (last_metrics, None),
            Err(error) if presented != 0 || last_metrics.is_some() => {
                let metrics = last_metrics.map(|mut metrics| {
                    metrics.video_queue = crate::video_packet::final_stats();
                    metrics.video_recovered = crate::video_stream::recovered();
                    metrics
                });
                (metrics, Some(error))
            }
            Err(error) if render_error.is_none() => return Err(error),
            Err(_) => (last_metrics, None),
        };
        let ended_with_error = render_error.or(ended_with_error);
        let superseded = latest
            .into_inner()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .superseded;
        let (input_queue_p95, input_to_transport_p95) = crate::input_send::input_delay();
        let name = unsafe { beam_window_renderer(window) };
        let renderer = NonNull::new(name.cast_mut()).map_or_else(
            || String::from("SDL"),
            |name| {
                unsafe { CStr::from_ptr(name.as_ptr()) }
                    .to_string_lossy()
                    .into_owned()
            },
        );
        Ok(Presentation {
            renderer,
            overlay_gpu_updates: unsafe { beam_window_overlay_renders(window) },
            presented,
            superseded,
            preview_frames,
            first_presented,
            metrics,
            telemetry: display.report(worker_telemetry),
            ended_with_error,
            recovery: recovery.stats,
            graphics_hresult: {
                let value = unsafe { beam_window_device_error(window) };
                (value != 0).then_some(value)
            },
            audio: client_audio.then(audio::stats),
            input_queue_p95,
            input_queue: crate::input_send::stats(),
            input_to_transport_p95,
            geometry: WindowGeometry::read(window),
        })
    }

    fn present_until_closed(
        &self,
        latest: &Mutex<Pending>,
        start: Instant,
        state: &mut SessionInput,
        mut ui: Option<&mut dyn SessionUi>,
        mut wait_for_video: bool,
        software_requested: &AtomicBool,
        recovery: &mut recovery::Recovery,
        progress: &mut RenderProgress,
        finished: impl Fn() -> bool,
    ) -> Result<bool> {
        let window = self.handle.as_ptr();
        let mut previous_present: Option<(Instant, u64)> = None;
        let mut displayed_fps = None;
        let mut message = None;
        let mut pads = Gamepads::default();
        let mut retry_pads = self.gamepad;
        let mut first_overlay = true;
        let mut last_stats = None;
        let mut preview_visible = false;
        let mut preview_buffer = Vec::new();
        let mut drawing_cursor = false;
        let mut toasts = Toasts::default();
        let mut ink = Vec::new();
        let mut last_surface = [0.0; 2];
        let mut last_notice = None;
        let mut grab = false;

        loop {
            if ui.as_deref().is_some_and(SessionUi::should_close) {
                pads.release();
                return Ok(true);
            }
            let now = Instant::now();
            let show_modes = state.overlay.settings().mode_toasts;
            let old_mode = state.input.enabled;
            let old_capture = (state.input.captured, state.input.wants_relative);
            let old_brush = state.overlay.settings().brush;
            state.drawing.set_brush(old_brush);
            let wake = [toasts.wait(now), state.drawing.preview_wait(now)]
                .into_iter()
                .flatten()
                .min();
            let mut actions = wait_for_events(window, state, wake, |active, focused| {
                if let Some(ui) = ui.as_deref_mut() {
                    ui.clipboard_context(progress.first_presented.is_some() && active, focused);
                }
            });
            let now = Instant::now();
            if actions & DEVICE_FAILED != 0 {
                return Err(renderer_error(window));
            }
            if actions & DEVICE_RESET != 0 {
                software_requested.store(true, Ordering::Release);
                let (_, send) = recovery.request(Instant::now(), Cause::Graphics);
                if send {
                    crate::control_recovery::LiRequestIdrFrame();
                }
                first_overlay = true;
            }
            if let Some(action) = state.overlay.action.take() {
                match action {
                    Action::Screen(number, separate) => {
                        actions = (actions & !(DISPLAY_MASK | DETACH_DISPLAY))
                            | (i32::from(number) << DISPLAY_SHIFT)
                            | if separate { DETACH_DISPLAY } else { 0 };
                    }
                    Action::Volume(percent) => match audio::set_volume(percent) {
                        Ok(()) => {
                            let was = state.overlay.volume();
                            state.overlay.set_volume(percent);
                            if (was == 0) != (percent == 0) {
                                toasts.mode(
                                    now,
                                    show_modes,
                                    if percent == 0 {
                                        "Звук выключен"
                                    } else {
                                        "Звук включён"
                                    },
                                    Tone::Blue,
                                );
                            }
                        }
                        Err(error) => {
                            message = Some(format!("Не удалось включить звук. {error}"));
                            self.update_title(&state.input, message.as_deref());
                        }
                    },
                    Action::Control => {
                        if !state.input.release_all(Packet::send) {
                            actions |= INPUT_FAILED;
                        }
                        if state.input.toggle() {
                            actions |= MODE_CHANGED;
                        }
                    }
                    Action::SecureAttention => {
                        if !state.input.secure_attention(Packet::send) {
                            actions |= INPUT_FAILED;
                        }
                    }
                    Action::Cursor if state.input.exclusive => {
                        state.input.captured = !state.input.captured;
                        if !state.input.release_all(Packet::send) {
                            actions |= INPUT_FAILED;
                        }
                        actions |= MODE_CHANGED;
                    }
                    Action::Cursor => {
                        state.input.wants_relative = !state.input.wants_relative;
                        if state.input.wants_relative {
                            state.input.captured = true;
                        }
                        actions |= MODE_CHANGED;
                    }
                    Action::DrawingToggle => {
                        let enabled = !state.drawing.enabled();
                        state.drawing.set_enabled(enabled);
                        state.overlay.set_drawing_enabled(enabled);
                        toasts.mode(
                            now,
                            show_modes,
                            if enabled {
                                "Рисование: Вкл"
                            } else {
                                "Рисование: Выкл"
                            },
                            Tone::Blue,
                        );
                        actions |= REDRAW;
                    }
                    Action::Fullscreen => actions |= FULLSCREEN,
                    Action::Stretch => {
                        let stretch = !state.overlay.settings().stretch;
                        if unsafe { beam_window_stretch(window, stretch) } {
                            state.overlay.set_stretch(stretch);
                            toasts.mode(
                                now,
                                show_modes,
                                if stretch {
                                    "Растянуть на весь экран: Вкл"
                                } else {
                                    "Растянуть на весь экран: Выкл"
                                },
                                Tone::Blue,
                            );
                            actions |= REDRAW;
                        }
                    }
                    Action::Close => actions |= CLOSE,
                    Action::Preview(number) => state.pip.action = Some(PreviewAction::Show(number)),
                    Action::ClosePreview => state.pip.action = Some(PreviewAction::Close),
                    Action::ClearDrawing => {
                        state.drawing.cancel_stroke();
                        if let Some(ui) = ui.as_deref_mut() {
                            ui.drawing(DrawingCommand::Clear);
                        }
                    }
                    _ => {}
                }
            }
            if actions & INPUT_FAILED != 0 {
                return Err(Error::other(crate::SessionEnd(crate::INPUT_QUEUE_OVERFLOW)));
            }
            if actions & CLOSE != 0 {
                pads.release();
                return Ok(true);
            }
            if actions & FULLSCREEN != 0 {
                if unsafe { beam_window_fullscreen(window) } {
                    toasts.mode(
                        now,
                        show_modes,
                        if unsafe { beam_window_is_fullscreen(window) } {
                            "Полный экран"
                        } else {
                            "Оконный режим"
                        },
                        Tone::Blue,
                    );
                } else {
                    eprintln!("Beam: {0}", window_error());
                }
            }
            if old_mode != state.input.enabled {
                let (text, tone) = if state.input.enabled {
                    ("Режим: Управление", Tone::Green)
                } else {
                    ("Режим: Только просмотр", Tone::Amber)
                };
                toasts.mode(now, show_modes, text, tone);
            }
            if old_capture != (state.input.captured, state.input.wants_relative) {
                let captured = state.input.captured && state.input.wants_relative;
                state.overlay.set_cursor_capture(captured);
                toasts.mode(
                    now,
                    show_modes,
                    if captured {
                        "Курсор захвачен"
                    } else {
                        "Курсор освобождён"
                    },
                    Tone::Blue,
                );
            }
            if old_brush.eraser != state.overlay.settings().brush.eraser {
                toasts.mode(
                    now,
                    show_modes,
                    if state.overlay.settings().brush.eraser {
                        "Ластик"
                    } else {
                        "Кисть"
                    },
                    Tone::Blue,
                );
            }
            let mut refresh_title = actions & MODE_CHANGED != 0;
            if refresh_title {
                state.overlay.set_control(state.input.enabled);
            }
            if let Some(ui) = ui.as_deref_mut() {
                ui.clipboard_context(
                    progress.first_presented.is_some() && state.input.enabled,
                    state.input.focused(),
                );
                let number = ((actions & DISPLAY_MASK) >> DISPLAY_SHIFT) as u8;
                if number != 0 && actions & DETACH_DISPLAY == 0
                    || state.pip.action == Some(PreviewAction::Swap)
                {
                    state.drawing.cancel_stroke();
                    ui.stop_drawing();
                }
                let failed = state
                    .drawing
                    .take(Instant::now(), state.overlay.settings().brush)
                    .is_some_and(|command| !ui.drawing(command));
                let drawing_error = ui
                    .drawing_error()
                    .or_else(|| failed.then(|| "Очередь рисования занята".into()));
                if let Some(error) = drawing_error {
                    state.drawing.cancel_stroke();
                    ui.stop_drawing();
                    message = Some(format!("Рисование: {error}"));
                    refresh_title = true;
                    actions |= REDRAW;
                }
                let mut update = ui.poll();
                if number != 0 && progress.presented > 0 {
                    update = ui
                        .select_display(number, actions & DETACH_DISPLAY != 0)
                        .or(update);
                }
                if let Some(text) = update {
                    if text.starts_with("Смена монитора") {
                        toasts.mode(now, show_modes, text.clone(), Tone::Blue);
                    }
                    message = Some(text);
                    refresh_title = true;
                }
                if let Some(success) = ui.clipboard_notice() {
                    toasts.mode(
                        now,
                        show_modes,
                        if success {
                            "Текст передан через буфер обмена"
                        } else {
                            "Не удалось синхронизировать буфер обмена"
                        },
                        if success { Tone::Blue } else { Tone::Amber },
                    );
                }
                if state.overlay.changed {
                    ui.save_overlay(state.overlay.settings());
                    state.overlay.changed = false;
                }
                if let Some(action) = state.pip.action.take()
                    && let Some(text) = ui.preview(action)
                {
                    message = Some(text);
                    refresh_title = true;
                }
                let (active, has_frame) = ui.preview_frame(&mut preview_buffer);
                if !active && preview_visible {
                    toasts.mode(now, show_modes, "BeamPiP: Выкл", Tone::Blue);
                    preview_visible = false;
                    state.pip.set_visible(false);
                    state.overlay.set_preview(false);
                    preview::clear(window);
                    actions |= REDRAW;
                }
                let restore = active && preview_visible && actions & DEVICE_RESET != 0;
                if (has_frame || restore) && preview::upload(window, &preview_buffer) {
                    progress.preview_frames += u64::from(has_frame);
                    if !preview_visible {
                        toasts.mode(now, show_modes, "BeamPiP: Вкл", Tone::Blue);
                    }
                    preview_visible = true;
                    state.pip.set_visible(true);
                    state.overlay.set_preview(true);
                    actions |= REDRAW;
                }
            }
            if refresh_title {
                self.update_title(&state.input, message.as_deref());
            }
            if self.gamepad && (retry_pads || actions & (GAMEPAD | REDRAW) != 0) {
                retry_pads = !pads.poll(
                    window,
                    state.input.focused()
                        && !state.overlay.blocks_gamepad()
                        && !state.drawing.capturing(),
                );
            }
            if self.gamepad {
                pads.apply_feedback(window);
            }
            let capture = progress.presented > 0
                && state.input.enabled
                && state.input.focused()
                && state.input.captured
                && state.input.wants_relative
                && !state.drawing.capturing()
                && !state.overlay.blocks_gamepad();
            let exclusive = progress.presented > 0
                && state.input.exclusive
                && state.input.enabled
                && state.input.focused()
                && state.input.captured
                && !state.overlay.blocks_gamepad();
            if exclusive != grab {
                unsafe {
                    beam_window_grab(
                        window,
                        exclusive
                            && state
                                .overlay
                                .settings()
                                .system_keys
                                .unwrap_or(self.full_capture),
                        exclusive,
                    );
                }
                grab = exclusive;
                toasts.mode(
                    now,
                    show_modes,
                    if grab {
                        "Полный захват · Ctrl+Alt — освободить"
                    } else {
                        "Управление освобождено"
                    },
                    Tone::Blue,
                );
            }
            if capture != state.input.relative
                && unsafe { beam_window_relative_mouse(window, capture) }
            {
                state.input.relative = capture;
            }
            let draw_cursor = !state.input.relative
                && (state.drawing.armed() || state.drawing.capturing())
                && state.input.focused()
                && !state.overlay.blocks_gamepad();
            if draw_cursor != drawing_cursor {
                drawing_cursor = draw_cursor;
                unsafe { beam_window_drawing_cursor(window, drawing_cursor) };
            }
            let (frame, stats, size, superseded) = {
                let mut pending = latest
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                (
                    pending.frame.take(),
                    pending.stats,
                    pending.size,
                    pending.superseded,
                )
            };
            if state.pip.set_viewport(size.0, size.1) || state.pip.tick(Instant::now()) {
                actions |= REDRAW;
            }
            unsafe { beam_window_pip_cursor(window, state.pip.cursor() as u8) };
            if let Some(stats) = stats {
                toasts.network(now, stats.poor, show_modes);
                if let Some((at, count)) = previous_present
                    && stats.at > at
                {
                    displayed_fps = Some(
                        (progress.presented - count) as f64
                            / stats.at.duration_since(at).as_secs_f64(),
                    );
                    previous_present = Some((stats.at, progress.presented));
                }
            }
            if state.overlay.shows_stats() {
                if let Some(stats) = stats {
                    let identity = (stats.at, stats.at.elapsed() < Duration::from_secs(3));
                    if last_stats != Some(identity) {
                        last_stats = Some(identity);
                        if state.overlay.set_stats(stats.lines(
                            progress.display.report(stats.telemetry),
                            displayed_fps,
                            superseded,
                            ui.as_deref().and_then(SessionUi::adaptation),
                        )) {
                            actions |= REDRAW;
                        }
                    }
                }
            } else {
                last_stats = None;
            }
            let minimized = unsafe { beam_window_minimized(window) };
            if !finished() && !minimized {
                let now = Instant::now();
                if progress.presented == 0 && crate::control_recovery::beam_recovery_has_video() {
                    recovery.media_received(now);
                }
                if frame.is_none() && (recovery.stalled(now) || recovery.cause().is_some()) {
                    let (changed, send) =
                        recovery.request(now, recovery.cause().unwrap_or(Cause::Link));
                    if send {
                        crate::control_recovery::LiRequestIdrFrame();
                    }
                    if changed {
                        actions |= REDRAW;
                    }
                }
            }
            let notice = recovery.cause().map(Cause::notice);
            if notice != last_notice {
                toasts.connection(now, recovery.cause() == Some(Cause::Link));
                if recovery.cause() == Some(Cause::Graphics) {
                    toasts.show(now, Cause::Graphics.notice(), Tone::Amber);
                }
                last_notice = notice;
            }
            let mut surface = last_surface;
            if unsafe { beam_window_overlay_metrics(window, &mut surface) }
                && last_surface != surface
            {
                state.overlay.set_surface(surface);
                last_surface = surface;
                actions |= REDRAW;
            }
            let motion = toasts.tick(now);
            let ink_changed = state.drawing.preview_changed(now);
            if first_overlay || motion || ink_changed || actions & (REDRAW | MODE_CHANGED) != 0 {
                state.drawing.preview(state.overlay.surface(), &mut ink);
                state.overlay.render(window, toasts.view(), &ink);
                let (rect, opacity) = state.pip.appearance();
                preview::place(window, rect, opacity);
                first_overlay = false;
                actions |= REDRAW;
            }
            if wait_for_video && frame.is_some() {
                if let Some(ui) = ui.as_deref_mut() {
                    ui.before_window_shown()?;
                }
                if !unsafe { beam_window_show(window) } {
                    return Err(window_error());
                }
                wait_for_video = false;
            }
            let mut drew_frame = false;
            if frame.is_some() || actions & (REDRAW | FULLSCREEN) != 0 {
                let native_frame = frame
                    .as_ref()
                    .map_or(ptr::null(), |(frame, _)| frame.0.as_ptr().cast_const());
                match unsafe { beam_window_draw(window, native_frame) } {
                    -4..=-2 => {
                        if frame.is_some() {
                            software_requested.store(true, Ordering::Release);
                        }
                        let (_, send) = recovery.request(Instant::now(), Cause::Graphics);
                        if send {
                            crate::control_recovery::LiRequestIdrFrame();
                        }
                        first_overlay = true;
                    }
                    -1 => {
                        pads.release();
                        return Err(renderer_error(window));
                    }
                    1 if frame.is_some() => {
                        drew_frame = true;
                        let now = Instant::now();
                        if recovery.frame_presented(now) {
                            first_overlay = true;
                        }
                        if progress.presented == 0 {
                            progress.first_presented = Some(start.elapsed());
                            previous_present = Some((now, 0));
                            if let Some(ui) = ui.as_deref_mut() {
                                ui.first_frame_presented();
                            }
                            if let Some(text) = ui.as_deref_mut().and_then(SessionUi::start_preview)
                            {
                                self.update_title(&state.input, Some(&text));
                                message = Some(text);
                            }
                        }
                        progress.presented += 1;
                        if let Some((_, Some(timing))) = frame.as_ref() {
                            let rtt = stats
                                .filter(|stats| {
                                    now.duration_since(stats.at) < Duration::from_secs(3)
                                })
                                .and_then(|stats| stats.rtt)
                                .map(|(rtt, _)| rtt);
                            progress.display.record(*timing, now, rtt);
                        }
                    }
                    _ => {}
                }
            }
            if finished() {
                return Ok(false);
            }
            if !minimized
                && !drew_frame
                && let Some(cause) = recovery.check_deadline(Instant::now())
            {
                return Err(match cause {
                    Cause::Link if progress.presented == 0 => {
                        Error::other(crate::MissingFirstVideoFrame)
                    }
                    Cause::Link => Error::other(crate::SessionEnd(crate::VIDEO_STALLED)),
                    Cause::Graphics => renderer_error(window),
                });
            }
        }
    }

    fn update_title(&self, input: &Input, message: Option<&str>) {
        if !input.allowed && message.is_none() {
            return;
        }
        let mut title = self.title.to_string_lossy().into_owned();
        if input.allowed {
            title.push_str(if input.enabled {
                if input.captured {
                    " · Управление"
                } else {
                    " · Ввод отпущен"
                }
            } else {
                " · Только просмотр"
            });
        }
        if let Some(message) = message {
            title.push_str(" · ");
            title.extend(message.chars().filter(|ch| !ch.is_control()).take(180));
        }
        if let Ok(title) = CString::new(title) {
            unsafe { beam_window_title(self.handle.as_ptr(), title.as_ptr()) };
        }
    }
}

#[repr(C)]
#[derive(Default)]
struct WindowEvent {
    input: Event,
    actions: i32,
    flush: bool,
}

const _: () = assert!(size_of::<WindowEvent>() == 56);

fn wait_for_events(
    window: *mut c_void,
    state: &mut SessionInput,
    wake: Option<Duration>,
    mut on_focus: impl FnMut(bool, bool),
) -> i32 {
    let mut event = WindowEvent::default();
    let mut timeout = if state.pip.animating() {
        ANIMATION_WAIT_MS
    } else {
        IDLE_WAIT_MS
    };
    for wait in [wake, state.drawing.flush_wait(Instant::now())]
        .into_iter()
        .flatten()
    {
        if wait.is_zero() {
            return 0;
        }
        timeout = timeout.min(wait.as_nanos().div_ceil(1_000_000) as i32);
    }
    if !unsafe { beam_window_event(window, timeout, &mut event) } {
        return 0;
    }
    let mut now = Instant::now();
    let deadline = now + EVENT_BUDGET;
    let mut actions = 0;
    for index in 0..MAX_EVENTS {
        actions |= event.actions;
        if actions & CLOSE != 0 {
            return CLOSE;
        }
        if event.input.kind != 0 {
            if state.input.relative
                && state.input.focused()
                && !state.drawing.capturing()
                && state.drawing.wants_press(&event.input)
            {
                unsafe { beam_window_drawing_position(window, &mut event.input) };
            }
            if matches!(event.input.kind, input::FOCUS_GAINED | input::FOCUS_LOST) {
                on_focus(state.input.enabled, event.input.kind == input::FOCUS_GAINED);
            }
            let input = handle_input(state, &event.input, Packet::send);
            if input & CLOSE != 0 {
                return CLOSE;
            }
            if input & DISPLAY_ACTION != 0 {
                actions &= !DISPLAY_ACTION;
            }
            actions ^= input & FULLSCREEN;
            actions |= input & !FULLSCREEN;
        }
        now = Instant::now();
        if event.flush
            // Release relative capture before processing the rest of the drag.
            || (state.input.relative && state.drawing.capturing())
            || state.drawing.flush_wait(now) == Some(Duration::ZERO)
            || index + 1 == MAX_EVENTS
            || now >= deadline
            || !unsafe { beam_window_event(window, 0, &mut event) }
        {
            break;
        }
    }
    actions
}

fn handle_input(
    state: &mut SessionInput,
    event: &Event,
    mut send: impl FnMut(Packet) -> bool,
) -> i32 {
    let pointer = matches!(event.kind, input::BUTTON | input::MOTION | input::WHEEL);
    if !pointer {
        state.drawing.handle(event);
        state.input.suspended = state.drawing.capturing();
    }
    if pointer && state.drawing.capturing() {
        state.drawing.handle(event);
        state.input.suspended = state.drawing.capturing();
        return if state.input.suspended { 0 } else { GAMEPAD };
    }
    let now = Instant::now();
    if !state.input.relative && pointer && state.pip.dragging() {
        // A drag owns the pointer until release, even over another overlay.
        return handle_preview_input(state, event, now, send).unwrap_or(0);
    }
    if (!state.input.relative || !pointer)
        && let Some(mut action) = state.overlay.handle(event)
    {
        if pointer && state.pip.clear_hover() {
            action |= REDRAW;
        }
        if event.kind == input::BUTTON {
            state.drawing.end_stroke();
        }
        if event.kind != input::MOTION && action & REDRAW != 0 && !state.input.release_all(send) {
            return CLOSE;
        }
        return action;
    }
    let cursor = state.pip.cursor();
    let animating = state.pip.animating();
    if !state.input.relative
        && let Some(action) = handle_preview_input(state, event, now, &mut send)
    {
        return action;
    }
    if state.input.exclusive && !state.input.captured && pointer {
        if state.input.focused()
            && state.input.enabled
            && event.kind == input::BUTTON
            && event.flags & input::DOWN != 0
            && event.inside()
        {
            state.input.captured = true;
            return MODE_CHANGED;
        }
        return 0;
    }
    if pointer
        && state.input.focused()
        && (!state.input.relative || state.drawing.wants_press(event))
        && state.drawing.handle(event)
    {
        state.input.suspended = true;
        if !state.input.release_all(send) {
            return CLOSE;
        }
        return GAMEPAD;
    }
    state.input.handle(event, send)
        | if cursor != state.pip.cursor() || animating != state.pip.animating() {
            REDRAW
        } else {
            0
        }
}

fn handle_preview_input(
    state: &mut SessionInput,
    event: &Event,
    now: Instant,
    send: impl FnMut(Packet) -> bool,
) -> Option<i32> {
    let redraw = state.pip.handle(event, now)?;
    if event.kind == input::BUTTON && redraw && !state.input.release_all(send) {
        return Some(CLOSE);
    }
    Some(if redraw { REDRAW } else { 0 })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn drawing_consumes_the_gesture_and_restores_mouse_input_after_release() {
        for (can_control, control, relative) in [
            (true, true, false),
            (true, true, true),
            (true, false, false),
            (false, false, false),
        ] {
            let mut state = SessionInput {
                input: Input::new(can_control, control, true),
                overlay: Overlay::new(
                    OverlaySettings::default(),
                    1280,
                    720,
                    Vec::new(),
                    false,
                    false,
                    0,
                    can_control,
                    control,
                    true,
                    true,
                    String::new(),
                ),
                pip: pip::Layout::new(1280, 720),
                drawing: drawing::Drawing::new(true),
            };
            state.input.relative = relative;
            let mut packets = Vec::new();
            let click = || Event {
                kind: input::BUTTON,
                code: 1,
                x: 640.0,
                y: 360.0,
                width: 1280,
                height: 720,
                ..Event::default()
            };
            for event in [
                Event {
                    kind: input::KEY,
                    code: 224,
                    flags: input::DOWN,
                    modifiers: input::CTRL,
                    ..Event::default()
                },
                Event {
                    kind: input::MOTION,
                    dx: 4.0,
                    dy: 6.0,
                    ..Event::default()
                },
                Event {
                    flags: input::DOWN,
                    ..click()
                },
                Event {
                    kind: input::MOTION,
                    x: 650.0,
                    ..click()
                },
                Event {
                    kind: input::KEY,
                    code: 224,
                    ..Event::default()
                },
                click(),
            ] {
                assert_eq!(
                    handle_input(&mut state, &event, |packet| {
                        packets.push(packet);
                        true
                    }) & CLOSE,
                    0
                );
            }
            assert!(
                !packets
                    .iter()
                    .any(|packet| matches!(packet, Packet::Button { .. } | Packet::Pointer(..)))
            );
            assert_eq!(
                packets
                    .iter()
                    .filter(|packet| matches!(packet, Packet::Relative(..)))
                    .count(),
                usize::from(relative),
            );
            assert!(
                state
                    .drawing
                    .take(Instant::now(), Brush::default())
                    .is_some()
            );
            assert!(!state.input.suspended);
            handle_input(
                &mut state,
                &Event {
                    flags: input::DOWN,
                    ..click()
                },
                |packet| {
                    packets.push(packet);
                    true
                },
            );
            assert_eq!(
                packets.contains(&Packet::Button {
                    button: 1,
                    down: true
                }),
                control
            );
        }
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        unsafe { beam_window_free(self.handle.as_ptr()) }
    }
}

fn window_error() -> Error {
    // SDL keeps a thread-local, null-terminated error string.
    let message = audio::sdl_error();
    Error::other(format!("SDL: {message}"))
}

#[derive(Debug)]
pub struct GraphicsFailure {
    pub hresult: Option<i32>,
    detail: String,
}

impl std::fmt::Display for GraphicsFailure {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(out, "Не удалось восстановить изображение. {}", self.detail)?;
        if let Some(code) = self.hresult {
            write!(out, " (HRESULT 0x{:08X})", code as u32)?;
        }
        Ok(())
    }
}

impl std::error::Error for GraphicsFailure {}

fn renderer_error(window: *const c_void) -> Error {
    let code = unsafe { beam_window_device_error(window) };
    Error::other(GraphicsFailure {
        hresult: (code != 0).then_some(code),
        detail: audio::sdl_error(),
    })
}
