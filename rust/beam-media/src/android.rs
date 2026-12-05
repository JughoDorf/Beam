//! Android consumes the same encrypted RTP/RTSP and bounded queues as Windows.
use std::{
    io::{self, ErrorKind},
    panic::{AssertUnwindSafe, catch_unwind},
    slice,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
    },
    time::{Duration, Instant},
};

use beam_client_core::session::{EncodedPacket, PacketSink, Track};

use crate::{
    Connection, IN_USE, NetworkObservation, StreamRequest, VideoCodec, control_recovery,
    network_observation, network_parameters, transport, video_packet, with_watchdog,
};

pub trait Sink: PacketSink {
    fn video_format(&self, codec: VideoCodec, width: i32, height: i32, fps: i32) -> io::Result<()>;
    fn audio_format(&self, rate: i32, channels: i32, samples: i32) -> io::Result<()>;
}

struct Callbacks {
    sink: Arc<dyn Sink>,
    audio_pts: i64,
    audio_step: i64,
}
static CALLBACKS: Mutex<Option<Callbacks>> = Mutex::new(None);

pub struct Lease;
impl Lease {
    pub fn reserve() -> io::Result<Self> {
        IN_USE
            .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
            .map(|_| Self)
            .map_err(|_| io::Error::new(ErrorKind::AlreadyExists, "A Beam session is active"))
    }
}
impl Drop for Lease {
    fn drop(&mut self) {
        IN_USE.store(false, Ordering::Release);
    }
}

struct CallbackGuard;
impl Drop for CallbackGuard {
    fn drop(&mut self) {
        CALLBACKS
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .take();
    }
}

pub struct ResultInfo {
    pub code: i32,
    pub sample: NetworkObservation,
    pub keyframe_requests: u32,
}

pub fn sample() -> NetworkObservation {
    network_observation()
}
pub fn record_decode(us: u64) {
    network_observation::record_decode(us);
}
pub fn cancel() {
    transport::cancel();
}
pub fn keyframe_requests() -> u32 {
    control_recovery::keyframe_requests()
}
pub fn request_keyframe() {
    control_recovery::LiRequestIdrFrame();
}

pub fn retryable(code: i32) -> bool {
    crate::SessionEnd(code).retryable()
        || crate::media_receive::is_route_error(code)
        || code == crate::socket::WSAETIMEDOUT
        || code == crate::socket::WSAECONNRESET
        || code == crate::socket::WSAECONNREFUSED
}

pub fn run(
    _lease: &Lease,
    request: StreamRequest<'_>,
    supported: i32,
    sink: Arc<dyn Sink>,
    stop: &AtomicBool,
    mut tick: impl FnMut(),
) -> io::Result<ResultInfo> {
    let StreamRequest {
        host,
        mode,
        key,
        iv,
        client_audio,
        audio_layout,
        desktop_control,
        start_control,
        gamepad,
        retry_on_startup_loss,
        ..
    } = request;
    let selected = if supported & VideoCodec::Av1 as i32 != 0 {
        VideoCodec::Av1
    } else if supported & VideoCodec::Hevc as i32 != 0 {
        VideoCodec::Hevc
    } else {
        VideoCodec::H264
    };
    let mut formats = selected.allowed_formats(host.codec_modes, supported);
    if formats == 0 {
        return Err(io::Error::new(
            ErrorKind::Unsupported,
            "No common hardware video format",
        ));
    }
    transport::reset();
    GAMEPAD_ATTACHED.store(false, Ordering::Release);
    if stop.load(Ordering::Acquire) {
        return Ok(info(0));
    }
    *CALLBACKS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(Callbacks {
        sink: sink.clone(),
        audio_pts: 0,
        audio_step: 0,
    });
    let _callbacks = CallbackGuard;
    let (packet_size, network_mode) = network_parameters(host.peer);
    let params = Connection {
        address: host.address.as_ptr(),
        app_version: host.app_version.as_ptr(),
        rtsp_url: host.rtsp_url.as_ptr(),
        codec_modes: host.codec_modes,
        width: mode.width,
        height: mode.height,
        fps: mode.fps,
        bitrate: mode.bitrate_kbps,
        packet_size,
        network_mode,
        client_audio: i32::from(client_audio),
        audio_configuration: audio_layout.stream_config(),
        desktop_control: i32::from(desktop_control),
        gamepad: i32::from(gamepad),
        key: key.as_ptr(),
        iv: iv.as_ptr(),
        retry_on_startup_loss,
    };
    let connection = with_watchdog(
        Duration::from_secs(25),
        || transport::interrupt(),
        || unsafe { transport::connect(&params, (&raw mut formats).cast(), start_control) },
    )?;
    let _active = match connection {
        Ok(active) => active,
        Err(code) => {
            return Ok(info(if stop.load(Ordering::Acquire) {
                0
            } else {
                code
            }));
        }
    };
    let queue = video_packet::current().ok_or_else(|| io::Error::other("Missing video queue"))?;
    let mut compressed = Vec::new();
    let mut clock = RtpClock::default();
    let mut last_tick = Instant::now();
    loop {
        if stop.load(Ordering::Acquire) {
            return Ok(info(0));
        }
        let code = transport::termination();
        if code != i32::MAX {
            return Ok(info(code));
        }
        if last_tick.elapsed() >= Duration::from_millis(100) {
            tick();
            last_tick = Instant::now();
        }
        let Some(mut frame) = queue.wait_up_to(Duration::from_millis(30)) else {
            continue;
        };
        let Some(bytes) = frame.assemble(&mut compressed) else {
            continue;
        };
        let pts = clock.advance(frame.rtp_ticks());
        if sink
            .submit(EncodedPacket {
                track: Track::Video,
                bytes,
                pts_us: pts,
                key_frame: frame.keyframe(),
            })
            .is_ok()
        {
            frame.accept();
        }
    }
}

fn info(code: i32) -> ResultInfo {
    ResultInfo {
        code,
        sample: sample(),
        keyframe_requests: keyframe_requests(),
    }
}

#[derive(Default)]
struct RtpClock {
    last: Option<u32>,
    ticks: u64,
}
impl RtpClock {
    fn advance(&mut self, ticks: u32) -> i64 {
        if let Some(previous) = self.last {
            self.ticks = self
                .ticks
                .saturating_add(u64::from(ticks.wrapping_sub(previous)));
        }
        self.last = Some(ticks);
        (self.ticks.saturating_mul(1000) / 90).min(i64::MAX as u64) as i64
    }
}

fn guarded(callback: impl FnOnce() -> io::Result<()>) -> i32 {
    if matches!(catch_unwind(AssertUnwindSafe(callback)), Ok(Ok(()))) {
        0
    } else {
        -1
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_android_video_setup(format: i32, width: i32, height: i32, fps: i32) -> i32 {
    guarded(|| {
        let codec = VideoCodec::from_format(format).ok_or_else(|| {
            io::Error::new(
                ErrorKind::Unsupported,
                "Unsupported negotiated video format",
            )
        })?;
        let sink = CALLBACKS
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .as_ref()
            .map(|state| state.sink.clone())
            .ok_or_else(|| io::Error::other("Missing Android sink"))?;
        sink.video_format(codec, width, height, fps)
    })
}

#[unsafe(no_mangle)]
extern "C" fn beam_android_audio_setup(rate: i32, channels: i32, samples: i32) -> i32 {
    guarded(|| {
        if rate != 48_000 || channels != 2 || !(1..=2880).contains(&samples) {
            return Err(io::Error::new(
                ErrorKind::Unsupported,
                "Unsupported Opus layout",
            ));
        }
        let mut callbacks = CALLBACKS
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let state = callbacks
            .as_mut()
            .ok_or_else(|| io::Error::other("Missing Android sink"))?;
        state.audio_step = i64::from(samples) * 1_000_000 / i64::from(rate);
        let sink = state.sink.clone();
        drop(callbacks);
        sink.audio_format(rate, channels, samples)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_android_audio_packet(data: *const u8, size: i32) {
    if data.is_null() || !(1..=1500).contains(&size) {
        return;
    }
    let _ = guarded(|| {
        let (sink, pts) = {
            let mut callbacks = CALLBACKS
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            let state = callbacks
                .as_mut()
                .ok_or_else(|| io::Error::other("Missing Android sink"))?;
            let pts = state.audio_pts;
            state.audio_pts = pts.saturating_add(state.audio_step);
            (state.sink.clone(), pts)
        };
        let bytes = unsafe { slice::from_raw_parts(data, size as usize) };
        sink.submit(EncodedPacket {
            track: Track::Audio,
            bytes,
            pts_us: pts,
            key_frame: false,
        })
    });
}

static GAMEPAD_ATTACHED: AtomicBool = AtomicBool::new(false);

unsafe extern "C" {
    fn LiSendMouseMoveEvent(x: i16, y: i16) -> i32;
    fn LiSendHighResScrollEvent(delta: i16) -> i32;
    fn LiSendHighResHScrollEvent(delta: i16) -> i32;
    fn LiSendUtf8TextEvent(data: *const u8, len: u32) -> i32;
    fn LiSendMousePositionEvent(x: i16, y: i16, width: i16, height: i16) -> i32;
    fn LiSendMouseButtonEvent(action: u8, button: i32) -> i32;
    fn LiSendKeyboardEvent(key: i16, action: u8, modifiers: u8) -> i32;
    fn LiSendControllerArrivalEvent(slot: u8, mask: u16, kind: u8, buttons: u32, caps: u16) -> i32;
    fn LiSendControllerEvent(
        buttons: i32,
        left: u8,
        right: u8,
        lx: i16,
        ly: i16,
        rx: i16,
        ry: i16,
    ) -> i32;
}

pub fn pointer(x: i16, y: i16) -> bool {
    transport::send(false, || unsafe {
        LiSendMousePositionEvent(x, y, 32767, 32767)
    })
}
pub fn motion(x: i16, y: i16) -> bool {
    transport::send(false, || unsafe { LiSendMouseMoveEvent(x, y) })
}

pub fn scroll(vertical: i16, horizontal: i16) -> bool {
    let v =
        vertical == 0 || transport::send(false, || unsafe { LiSendHighResScrollEvent(vertical) });
    let h = horizontal == 0
        || transport::send(false, || unsafe { LiSendHighResHScrollEvent(horizontal) });
    v && h
}

pub fn text(text: &str) -> bool {
    !text.is_empty()
        && text.len() <= 4096
        && !text.contains('\0')
        && transport::send(false, || unsafe {
            LiSendUtf8TextEvent(text.as_ptr(), text.len() as u32)
        })
}
pub fn mouse_button(down: bool, button: i32) -> bool {
    transport::send(false, || unsafe {
        LiSendMouseButtonEvent(if down { 0x07 } else { 0x08 }, button)
    })
}
pub fn keyboard(down: bool, key: i16, modifiers: u8) -> bool {
    transport::send(false, || unsafe {
        LiSendKeyboardEvent(key, if down { 0x03 } else { 0x04 }, modifiers)
    })
}
pub fn gamepad(buttons: i32, axes: [i16; 4], triggers: [u8; 2], kind: u8) -> bool {
    transport::send(true, || unsafe {
        if !GAMEPAD_ATTACHED.load(Ordering::Acquire) {
            let code = LiSendControllerArrivalEvent(0, 1, kind, 0x20f7ff, 1);
            if code != 0 {
                return code;
            }
            GAMEPAD_ATTACHED.store(true, Ordering::Release);
        }
        LiSendControllerEvent(
            buttons,
            triggers[0],
            triggers[1],
            axes[0],
            axes[1],
            axes[2],
            axes[3],
        )
    })
}
