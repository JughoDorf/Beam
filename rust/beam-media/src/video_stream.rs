use crate::socket::{OwnedSocket, own, raw_socket};
use crate::{
    Connection, VideoCodec, control_recovery, media_ping, media_receive,
    network_observation::{NetworkObservation, beam_network_video_frame, wire_observation},
    packet_crypto::{VIDEO_PREFIX, VideoReceiver},
    rtsp_tcp, transport,
    video_packet::{self, Control},
    video_reorder::{Callbacks, Packet, VideoQueue},
};
use std::{
    collections::VecDeque,
    ffi::c_void,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use crate::socket::{
    INVALID_SOCKET, SOCKADDR_STORAGE, SOCKET, WSAGetLastError,
};

const PACKETS_BUFFERED: i32 = 2048;
const RTP_HEADER: usize = 12;
const RTP_MAX_HEADER: i32 = 16;
const POLL_MS: i32 = 100;
const MAX_DEFERRED_PACKETS: usize = 64;

const REORDER_LIMIT_MS: u32 = 16;

fn reorder_wait(spread_ms: u32, jitter_us: u32) -> Duration {
    let jitter_ms = jitter_us.div_ceil(1000);
    Duration::from_millis(u64::from(
        3 + spread_ms.max(jitter_ms).clamp(1, REORDER_LIMIT_MS - 3),
    ))
}

// Compare successive RTP timestamps with local arrival intervals. Sampling a
// frame once avoids measuring the encoder's packet burst as network jitter.
#[derive(Default)]
struct ArrivalJitter {
    previous: Option<(u32, Instant)>,
    estimate_us: u32,
}

impl ArrivalJitter {
    fn observe(&mut self, rtp_ticks: u32, now: Instant) {
        if let Some((before, at)) = self.previous {
            let ticks = rtp_ticks.wrapping_sub(before);
            if ticks == 0 || ticks > i32::MAX as u32 {
                return;
            }
            let sent_us = i64::from(ticks) * 100 / 9;
            let arrival_us = now.saturating_duration_since(at).as_micros().min(500_000) as i64;
            if sent_us <= 500_000 {
                let variation = (arrival_us - sent_us).unsigned_abs().min(50_000) as u32;
                self.estimate_us = (7 * self.estimate_us + variation + 4) / 8;
            }
        }
        self.previous = Some((rtp_ticks, now));
        crate::network_observation::record_video_jitter(self.estimate_us);
    }
}
const FIRST_FRAME_TIMEOUT: Duration = Duration::from_secs(10);
const EARLY_RETRY_MINIMUM: Duration = Duration::from_secs(3);
const LOSS_WINDOW: Duration = Duration::from_secs(1);
const LEGACY_VIDEO_PORT: u16 = 47996;
const VIDEO_PING: usize = 1;
const NO_TRAFFIC: i32 = -100;
pub(crate) const NO_FRAME: i32 = -101;

#[repr(C)]
#[derive(Clone, Copy)]
struct Setup {
    packet_size: i32,
    format: i32,
    version: [i32; 3],
    encrypted: bool,
    sunshine: bool,
    rfi: bool,
}

#[repr(C)]
struct Ping {
    payload: [u8; 16],
    _sequence: u32,
}

unsafe extern "C" {
    static mut RemoteAddr: SOCKADDR_STORAGE;
    static mut AddrLen: i32;
    static mut AppVersionQuad: [i32; 4];
    static mut VideoPortNumber: u16;
    static mut VideoPingPayload: Ping;
    fn beam_video_setup() -> Setup;
    fn beam_video_setup_renderer(decoder: *mut c_void) -> i32;
    fn beam_video_start_renderer();
    fn beam_video_stop_renderer();
    fn beam_video_cleanup_renderer();
    fn beam_video_open_socket(receive_buffer: i32) -> SOCKET;
    fn PltGetMicroseconds() -> u64;
    fn setNonFatalRecvTimeoutMs(socket: SOCKET, timeout_ms: i32) -> i32;
}

const CONTROL: Control = Control {
    request_key: control_recovery::LiRequestIdrFrame,
    saw_key: notifyKeyFrameReceived,
    invalidate: control_recovery::connectionDetectedFrameLoss,
    received: control_recovery::connectionReceivedCompleteFrame,
};

const CALLBACKS: Callbacks = Callbacks {
    seen: control_recovery::connectionSawFrame,
    complete: |frame| beam_network_video_frame(frame, true),
    report: control_recovery::report_frame_fec,
    now_us: PltGetMicroseconds,
};

struct Stream {
    socket: OwnedSocket,
    stopping: Arc<AtomicBool>,
    receive: Option<JoinHandle<u32>>,
}

impl Drop for Stream {
    fn drop(&mut self) {
        unsafe { beam_video_stop_renderer() };
        video_packet::stop();
        self.stopping.store(true, Ordering::Release);
        media_ping::beam_media_ping_stop(VIDEO_PING);
        if let Some(worker) = self.receive.take()
            && let Ok(recovered) = worker.join()
        {
            RECOVERED.store(recovered, Ordering::Relaxed);
        }
        video_packet::detach();
        unsafe { beam_video_cleanup_renderer() };
    }
}

static ACTIVE: Mutex<Option<Stream>> = Mutex::new(None);
static KEYFRAME: AtomicBool = AtomicBool::new(false);
static RECOVERED: AtomicU32 = AtomicU32::new(0);

#[unsafe(no_mangle)]
extern "C" fn notifyKeyFrameReceived() {
    KEYFRAME.store(true, Ordering::Relaxed);
}

pub(super) fn initialize() {
    KEYFRAME.store(false, Ordering::Relaxed);
    RECOVERED.store(0, Ordering::Relaxed);
}

pub(super) fn recovered() -> u32 {
    RECOVERED.load(Ordering::Relaxed)
}

pub(super) extern "C" fn stop() {
    let stream = ACTIVE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .take();
    drop(stream);
}

pub(super) fn start(request: &Connection, decoder: *mut c_void) -> i32 {
    match open(request, decoder) {
        Ok(stream) => {
            *ACTIVE
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(stream);
            0
        }
        Err(error) => error,
    }
}

fn open(request: &Connection, decoder: *mut c_void) -> Result<Stream, i32> {
    let settings = unsafe { beam_video_setup() };
    if !(RTP_MAX_HEADER..=65507).contains(&settings.packet_size) {
        return Err(-1);
    }
    let codec = VideoCodec::from_format(settings.format).ok_or(-1)?;
    let capacity = settings.packet_size + RTP_MAX_HEADER;
    let cipher = if settings.encrypted {
        // Connection keeps the launch key alive through construction.
        let key = unsafe { &*request.key.cast::<[u8; 16]>() };
        Some(VideoReceiver::new(key).ok_or(-1)?)
    } else {
        None
    };
    let result = unsafe { beam_video_setup_renderer(decoder) };
    if result != 0 {
        return Err(result);
    }
    let raw = unsafe { beam_video_open_socket(PACKETS_BUFFERED * capacity) };
    if raw == INVALID_SOCKET {
        let error = socket_error();
        unsafe { beam_video_cleanup_renderer() };
        return Err(error);
    }
    let socket = unsafe { own(raw as _) };
    let mut stream = Stream {
        socket,
        stopping: Arc::new(AtomicBool::new(false)),
        receive: None,
    };
    unsafe { beam_video_start_renderer() };
    let stopping = Arc::clone(&stream.stopping);
    let retry_on_loss = request.retry_on_startup_loss && cipher.is_some();
    let mut queue = VideoQueue::activate(
        settings.version,
        codec,
        settings.sunshine,
        settings.rfi,
        CONTROL,
        CALLBACKS,
    );
    stream.receive = Some(
        thread::Builder::new()
            .name("BeamVideoRecv".into())
            .spawn(move || {
                if let Err(error) =
                    receive(raw, settings, cipher, retry_on_loss, &stopping, &mut queue)
                    && !stopping.load(Ordering::Acquire)
                {
                    transport::beam_transport_terminated(error);
                }
                queue.recovered()
            })
            .map_err(|error| error.raw_os_error().unwrap_or(-1))?,
    );

    let remote = &raw const RemoteAddr;
    let (length, port, payload, generation) = unsafe {
        (
            AddrLen,
            VideoPortNumber,
            VideoPingPayload.payload,
            AppVersionQuad[0],
        )
    };
    let legacy = if generation == 3 {
        let address = unsafe { media_ping::address_with_port(remote, length, LEGACY_VIDEO_PORT) }
            .ok_or(-1)?;
        Some(rtsp_tcp::connect_once(
            &address,
            length,
            Instant::now() + FIRST_FRAME_TIMEOUT,
            transport::beam_connection_interrupted,
        )?)
    } else {
        None
    };

    let result = unsafe {
        media_ping::beam_media_ping_start(
            VIDEO_PING,
            raw_socket(&stream.socket),
            remote,
            length,
            port,
            &payload,
        )
    };
    if result != 0 {
        return Err(result);
    }
    // Gen 3 starts sending video when the client closes this TCP connection.
    drop(legacy);
    Ok(stream)
}

fn socket_error() -> i32 {
    let error = unsafe { WSAGetLastError() };
    if error == 0 { -1 } else { error }
}

enum Startup {
    WaitingForTraffic(Instant),
    WaitingForKeyframe {
        deadline: Instant,
        loss: Option<StartupLoss>,
    },
    Playing,
}

impl Startup {
    fn on_traffic(&mut self, now: Instant, retry_on_loss: bool) {
        if matches!(self, Self::WaitingForTraffic(_)) {
            *self = Self::WaitingForKeyframe {
                deadline: now + FIRST_FRAME_TIMEOUT,
                loss: retry_on_loss.then(|| StartupLoss::new(now)),
            };
        }
    }

    fn check(&mut self, now: Instant, keyframe: bool) -> Result<(), i32> {
        if keyframe {
            *self = Self::Playing;
        }
        match self {
            Self::WaitingForTraffic(deadline) if now >= *deadline => Err(NO_TRAFFIC),
            Self::WaitingForKeyframe { deadline, loss } => {
                if now >= *deadline
                    || loss.as_mut().is_some_and(|loss| {
                        loss.check(now, || {
                            (wire_observation(), control_recovery::keyframe_requests())
                        })
                    })
                {
                    Err(NO_FRAME)
                } else {
                    Ok(())
                }
            }
            _ => Ok(()),
        }
    }
}

struct StartupLoss {
    earliest_retry: Instant,
    previous_check: Instant,
    previous: NetworkObservation,
    loss_windows: u8,
}

impl StartupLoss {
    fn new(now: Instant) -> Self {
        Self {
            earliest_retry: now + EARLY_RETRY_MINIMUM,
            previous_check: now,
            previous: NetworkObservation::default(),
            loss_windows: 0,
        }
    }

    fn check(&mut self, now: Instant, observe: impl FnOnce() -> (NetworkObservation, u32)) -> bool {
        let elapsed = now.saturating_duration_since(self.previous_check);
        if elapsed < LOSS_WINDOW {
            return false;
        }
        let (sample, keyframe_requests) = observe();
        let lost = sample.lost.saturating_sub(self.previous.lost);
        self.previous = sample;
        self.previous_check = now;

        // The stream is still receiving video but has not supplied a full keyframe.
        // Wait for repeated frame losses and recovery requests before giving up on it.
        let recent = sample
            .observed_at
            .is_some_and(|at| now.saturating_duration_since(at) < LOSS_WINDOW / 2);
        if elapsed <= LOSS_WINDOW * 2 && recent && lost >= 8 {
            self.loss_windows = self.loss_windows.saturating_add(1);
        } else {
            self.loss_windows = 0;
        }
        now >= self.earliest_retry && self.loss_windows >= 2 && keyframe_requests >= 3
    }
}

fn receive(
    socket: SOCKET,
    settings: Setup,
    cipher: Option<VideoReceiver>,
    retry_on_loss: bool,
    stopping: &AtomicBool,
    queue: &mut VideoQueue,
) -> Result<(), i32> {
    let packet_size = settings.packet_size as usize;
    let prefix = if cipher.is_some() { VIDEO_PREFIX } else { 0 };
    let capacity = packet_size + RTP_MAX_HEADER as usize + prefix;
    let use_select = unsafe { setNonFatalRecvTimeoutMs(socket, POLL_MS) } < 0;
    let mut packet = Packet::empty(capacity, 0).ok_or(-1)?;
    let mut startup = Startup::WaitingForTraffic(Instant::now() + FIRST_FRAME_TIMEOUT);
    let mut deferred = VecDeque::with_capacity(MAX_DEFERRED_PACKETS);
    let mut deadline = None::<Instant>;
    let mut jitter = ArrivalJitter::default();
    let mut receive_failure = media_receive::ReceiveGrace::default();
    while !stopping.load(Ordering::Acquire) {
        if !matches!(startup, Startup::Playing) {
            startup.check(Instant::now(), KEYFRAME.load(Ordering::Relaxed))?;
        }

        if deadline.is_some_and(|at| Instant::now() >= at) {
            for queued in deferred.drain(..) {
                queue.push(queued, packet_size, settings.rfi);
            }
            deadline = None;
        }
        let poll_ms = deadline.map_or(POLL_MS, |at| {
            at.saturating_duration_since(Instant::now())
                .as_micros()
                .div_ceil(1000)
                .max(1) as i32
        });
        let length = unsafe {
            media_receive::beam_rust_udp_receive(
                socket,
                packet.buffer(),
                capacity as i32,
                use_select || deadline.is_some(),
                poll_ms,
            )
        };
        if length != media_receive::OVERSIZED_DATAGRAM && length < 0 {
            receive_failure.retry(socket_error())?;
            continue;
        }
        receive_failure.check()?;
        if length < (prefix + RTP_HEADER) as i32 {
            continue;
        }
        // The socket wrote exactly these bytes within the allocation.
        let datagram = unsafe { packet.received(length as usize) };
        if let Some(cipher) = &cipher {
            let hint = u32::from_le_bytes([datagram[12], datagram[13], datagram[14], datagram[15]]);
            // The frame number is a hint before authentication. It can discard
            // a packet, but only authenticated data advances the video queue.
            if hint != 0 && (hint.wrapping_sub(queue.frame()) as i32) < 0 {
                continue;
            }
            if !cipher.open(datagram) {
                continue;
            }
        }
        if matches!(startup, Startup::WaitingForTraffic(_)) {
            startup.on_traffic(Instant::now(), retry_on_loss);
        }
        receive_failure.received();
        packet.rtp_ready(prefix);
        let bytes = packet.bytes();
        if let Some(ticks) = bytes.get(4..8).and_then(|bytes| bytes.try_into().ok()) {
            jitter.observe(u32::from_ne_bytes(ticks), Instant::now());
        }
        packet.received_us = unsafe { PltGetMicroseconds() };
        if queue.has_incomplete_predecessor(&packet) {
            let now = Instant::now();
            let at = *deadline.get_or_insert_with(|| {
                let wait = reorder_wait(
                    transport::running_rtt().map_or(0, |(_, spread)| spread),
                    jitter.estimate_us,
                );
                crate::network_observation::record_reorder_wait(wait);
                now + wait
            });
            if deferred.len() < MAX_DEFERRED_PACKETS && now < at {
                deferred.push_back(packet);
                packet = Packet::empty(capacity, 0).ok_or(-1)?;
                continue;
            }
            // Release the budget before accepting more traffic from the new frame.
            for queued in deferred.drain(..) {
                queue.push(queued, packet_size, settings.rfi);
            }
            deadline = None;
        }
        let prior = queue.frame();
        packet = queue
            .push(packet, packet_size, settings.rfi)
            .or_else(|| Packet::empty(capacity, 0))
            .ok_or(-1)?;
        if queue.frame() != prior && deadline.take().is_some() {
            for queued in deferred.drain(..) {
                queue.push(queued, packet_size, settings.rfi);
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn measured_jitter_is_bounded_and_ignores_duplicates_and_rtp_wrap() {
        let start = Instant::now();
        let mut jitter = ArrivalJitter::default();
        jitter.observe(u32::MAX - 899, start);
        jitter.observe(u32::MAX - 899, start + Duration::from_millis(5));
        jitter.observe(900, start + Duration::from_millis(52));
        assert_eq!(jitter.estimate_us, 4_000);
        assert_eq!(
            reorder_wait(0, jitter.estimate_us),
            Duration::from_millis(7)
        );
        assert_eq!(reorder_wait(0, 40_000), Duration::from_millis(16));
    }

    #[test]
    fn reorder_wait_is_small_on_lan_and_bounded_on_unstable_links() {
        assert_eq!(reorder_wait(0, 0), Duration::from_millis(4));
        assert_eq!(reorder_wait(6, 0), Duration::from_millis(9));
        assert_eq!(reorder_wait(u32::MAX, 0), Duration::from_millis(16));
    }

    #[test]
    fn no_traffic_and_incomplete_video_report_distinct_startup_errors() {
        let now = Instant::now();
        let limit = now + FIRST_FRAME_TIMEOUT;
        let mut empty = Startup::WaitingForTraffic(limit);
        let mut partial = Startup::WaitingForTraffic(limit);
        partial.on_traffic(now, false);
        assert_eq!(empty.check(now, false), Ok(()));
        assert_eq!(empty.check(limit, false), Err(NO_TRAFFIC));
        assert_eq!(partial.check(now, false), Ok(()));
        assert_eq!(partial.check(limit, false), Err(NO_FRAME));
    }

    #[test]
    fn a_complete_frame_disarms_the_startup_timeout() {
        let now = Instant::now();
        let mut startup = Startup::WaitingForTraffic(now + FIRST_FRAME_TIMEOUT);
        startup.on_traffic(now, true);
        assert_eq!(startup.check(now, true), Ok(()));
        assert!(matches!(startup, Startup::Playing));
        assert_eq!(startup.check(now + FIRST_FRAME_TIMEOUT, false), Ok(()));
    }

    #[test]
    fn persistent_loss_and_keyframe_requests_can_retry_after_the_grace_period() {
        let start = Instant::now();
        let mut loss = StartupLoss::new(start);
        let mut sample = NetworkObservation::default();
        for seconds in 1..=3 {
            let now = start + Duration::from_secs(seconds);
            sample.received += 20;
            sample.lost += if seconds >= 2 { 10 } else { 0 };
            sample.observed_at = Some(now);
            assert_eq!(loss.check(now, || (sample, 3)), seconds == 3);
        }
    }

    #[test]
    fn a_recovered_route_keeps_the_original_profile_after_a_short_drop() {
        let start = Instant::now();
        let mut loss = StartupLoss::new(start);
        for (index, lost) in [26, 46, 49].into_iter().enumerate() {
            let now = start + LOSS_WINDOW * (index as u32 + 1);
            let sample = NetworkObservation {
                lost,
                observed_at: Some(now),
                ..NetworkObservation::default()
            };
            assert!(!loss.check(now, || (sample, 3)));
        }
    }

    #[test]
    fn burst_loss_sparse_frames_and_stale_observations_do_not_retry_early() {
        let start = Instant::now();
        let mut loss = StartupLoss::new(start);
        let mut sample = NetworkObservation::default();
        for (index, (received, lost, fresh)) in [
            (4, 25, true),
            (15, 1, true),
            (0, 1, true),
            (0, 5, true),
            (0, 25, false),
            (0, 25, true),
        ]
        .into_iter()
        .enumerate()
        {
            let now = start + LOSS_WINDOW * (index as u32 + 1);
            sample.received += received;
            sample.lost += lost;
            if fresh {
                sample.observed_at = Some(now);
            }
            assert!(!loss.check(now, || (sample, 3)));
        }
    }

    #[test]
    fn repeated_losses_wait_for_the_normal_timeout_without_keyframe_requests() {
        let start = Instant::now();
        let mut loss = StartupLoss::new(start);
        for seconds in 1..=4 {
            let now = start + Duration::from_secs(seconds);
            assert!(!loss.check(now, || (
                NetworkObservation {
                    lost: seconds * 20,
                    observed_at: Some(now),
                    ..NetworkObservation::default()
                },
                2
            )));
        }
    }
}
