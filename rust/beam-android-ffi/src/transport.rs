use std::{
    io::{self, ErrorKind},
    panic::{AssertUnwindSafe, catch_unwind},
    path::PathBuf,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, AtomicI32, AtomicU64, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

use beam_client_core::{
    clipboard,
    credentials::PairedHost,
    diagnostics,
    net::{self, VerifiedHost, connect_paired, request_xml},
    network::{Report, report_query},
    pairing,
    profiles::{Mode, StreamOptions},
    session::{
        EncodedPacket, PacketSink, Track, VideoRecovery, game_stream_version,
        verified_rtsp_endpoint,
    },
};
use beam_media::{AudioLayout, Host, StreamRequest, VideoMode, android};
use beam_protocol::{MAX_STATUS_BYTES, NetworkReply, Result, launch};
use ring::rand::{SecureRandom, SystemRandom};
use serde::Serialize;
use tokio::{
    sync::watch,
    time::{sleep, timeout},
};
use zeroize::Zeroizing;

pub struct Plan {
    pub paired: PairedHost,
    pub display: i32,
    pub profile: Mode,
    pub options: StreamOptions,
    pub formats: i32,
}

pub trait Listener: android::Sink {
    fn state(&self, name: &str, detail: &str);
}

#[derive(Default, Serialize)]
pub struct DisplayMetrics {
    pub decoder: String,
    pub hardware_decoder: bool,
    pub surface_width: i32,
    pub surface_height: i32,
    pub rendered_frames: u64,
    pub decode_us: u64,
}

#[derive(Default)]
struct State {
    display: DisplayMetrics,
    codec: Option<&'static str>,
    dimensions: (i32, i32, i32),
    recovery: VideoRecovery,
}
struct Route {
    host: Arc<VerifiedHost>,
    channel: Option<String>,
}

#[derive(Default)]
struct LiveNetwork {
    output: u32,
    active: bool,
}

pub struct SessionApi {
    events: Arc<EventSink>,
    stop: Arc<AtomicBool>,
    clipboard: bool,
}
impl SessionApi {
    pub async fn command(&self, kind: &str, value: &str) -> Result<Option<String>> {
        let route = self
            .events
            .route
            .lock()
            .map_err(|_| io::Error::other("Сеанс недоступен"))?
            .clone()
            .filter(|_| !self.stop.load(Ordering::Acquire))
            .ok_or_else(|| io::Error::other("Нет активного сеанса"))?;
        let host = &route.host;
        if matches!(kind, "copy" | "paste") {
            if !self.clipboard || self.events.view_only.load(Ordering::Acquire) {
                return Err(
                    io::Error::new(ErrorKind::PermissionDenied, "Буфер обмена отключён").into(),
                );
            }
            return clipboard::exchange(
                host,
                route.channel.as_deref(),
                (kind == "copy").then_some(value),
            )
            .await;
        }
        let query = match kind {
            "mode" if matches!(value, "0" | "1") => {
                if value == "0" && !host.info.allows_desktop_control() {
                    return Err(io::Error::new(
                        ErrorKind::PermissionDenied,
                        "Сервер разрешил только просмотр",
                    )
                    .into());
                }
                format!("/beam/mode?view={value}")
            }
            "display" if value.parse::<i32>().is_ok_and(|id| id > 0) => {
                format!("/beam/switch?appid={value}")
            }
            _ => {
                return Err(
                    io::Error::new(ErrorKind::InvalidInput, "Неизвестная команда сеанса").into(),
                );
            }
        };
        let mut path = format!("{query}&uniqueid={}", host.client_id.as_str());
        if let Some(channel) = &route.channel {
            path.push_str("&beamchannel=");
            path.push_str(channel);
        }
        let bytes = timeout(
            Duration::from_secs(2),
            paired_get(host, &path, MAX_STATUS_BYTES),
        )
        .await??;
        beam_protocol::read_status(std::str::from_utf8(&bytes)?)?;
        if kind == "mode" {
            self.events.view_only.store(value == "1", Ordering::Release);
        }
        if kind == "display" {
            if let Ok(display) = value.parse() {
                self.events.display.store(display, Ordering::Release);
            }
            android::request_keyframe();
        }
        Ok(None)
    }
}
struct EventSink {
    target: Arc<dyn Listener>,
    state: Mutex<State>,
    route: Mutex<Option<Arc<Route>>>,
    view_only: AtomicBool,
    bytes: AtomicU64,
    display: AtomicI32,
    network: Mutex<LiveNetwork>,
}
impl EventSink {
    fn poll(&self) {
        let (notify, request) = self
            .state
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .recovery
            .poll(Instant::now());
        if notify {
            self.target
                .state("recovering", "Восстановление соединения…");
        }
        if request {
            android::request_keyframe();
        }
    }
}
impl PacketSink for EventSink {
    fn submit(&self, packet: EncodedPacket<'_>) -> io::Result<()> {
        let video = packet.track == Track::Video;
        let key = packet.key_frame;
        if video {
            self.bytes
                .fetch_add(packet.bytes.len() as u64, Ordering::Relaxed);
        }
        self.target.submit(packet)?;
        if video {
            let notify = self
                .state
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .recovery
                .accepted(Instant::now(), key);
            if notify {
                self.target.state("running", "");
            }
        }
        Ok(())
    }
}
impl android::Sink for EventSink {
    fn video_format(
        &self,
        codec: beam_media::VideoCodec,
        width: i32,
        height: i32,
        fps: i32,
    ) -> io::Result<()> {
        {
            let mut state = self
                .state
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            state.codec = Some(codec.argument());
            state.dimensions = (width, height, fps);
            state.recovery.format(Instant::now());
        }
        self.target.video_format(codec, width, height, fps)
    }
    fn audio_format(&self, rate: i32, channels: i32, samples: i32) -> io::Result<()> {
        self.target.audio_format(rate, channels, samples)
    }
}

pub struct Session {
    worker: Option<JoinHandle<()>>,
    stop: Arc<AtomicBool>,
    cancel: watch::Sender<bool>,
    events: Arc<EventSink>,
    _lease: Arc<android::Lease>,
    clipboard: bool,
}

impl Session {
    pub fn start(plan: Plan, listener: Arc<dyn Listener>, reports: PathBuf) -> Result<Self> {
        let lease = Arc::new(android::Lease::reserve()?);
        let stop = Arc::new(AtomicBool::new(false));
        let (cancel, stopped) = watch::channel(false);
        let clipboard = plan.options.clipboard;
        let events = Arc::new(EventSink {
            target: listener,
            state: Mutex::default(),
            route: Mutex::default(),
            view_only: AtomicBool::new(plan.options.view_only),
            bytes: AtomicU64::default(),
            display: AtomicI32::new(plan.display),
            network: Mutex::default(),
        });
        let (worker_events, worker_stop, worker_lease) =
            (events.clone(), stop.clone(), lease.clone());
        let worker = thread::Builder::new()
            .name("Beam Android session".into())
            .spawn(move || {
                let started = Instant::now();
                let mut metrics = SessionMetrics::default();
                let result = catch_unwind(AssertUnwindSafe(|| {
                    let runtime = tokio::runtime::Builder::new_current_thread()
                        .enable_all()
                        .build()?;
                    runtime.block_on(run(
                        plan,
                        &worker_events,
                        worker_stop.clone(),
                        worker_lease,
                        stopped,
                        &mut metrics,
                    ))
                }));
                let reason = match result {
                    _ if worker_stop.load(Ordering::Acquire) => "Отсоединение".into(),
                    Ok(Ok(())) => "Сеанс завершён".into(),
                    Ok(Err(error)) => error.to_string(),
                    Err(_) => "Внутренняя ошибка медиасеанса".into(),
                };
                worker_events
                    .route
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .take();
                metrics.write(&reports, &worker_events, started, &reason);
                worker_events.target.state("ended", &reason);
            })?;
        Ok(Self {
            worker: Some(worker),
            stop,
            cancel,
            events,
            _lease: lease,
            clipboard,
        })
    }

    pub fn api(&self) -> SessionApi {
        SessionApi {
            events: self.events.clone(),
            stop: self.stop.clone(),
            clipboard: self.clipboard,
        }
    }

    pub fn desktop_allowed(&self) -> bool {
        !self.events.view_only.load(Ordering::Acquire)
    }

    pub fn statistics(&self) -> serde_json::Value {
        let sample = android::sample();
        let state = self
            .events
            .state
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let network = self
            .events
            .network
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        serde_json::json!({
            "frames": state.display.rendered_frames, "bytes": self.events.bytes.load(Ordering::Relaxed),
            "decoder": state.display.decoder, "decode_us": state.display.decode_us, "rtt": sample.rtt_ms,
            "jitter_us": sample.video_jitter_us, "poor": sample.poor, "expected": sample.packets_expected,
            "missing": sample.packets_missing, "recovered": sample.packets_recovered,
            "output_kbps": network.output, "abr": network.active,
        })
    }

    pub fn finished(&self) -> bool {
        self.worker.as_ref().is_none_or(JoinHandle::is_finished)
    }

    pub fn stop(&mut self) {
        self.stop.store(true, Ordering::Release);
        let _ = self.cancel.send(true);
        android::cancel();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }

    pub fn metrics(&self, display: DisplayMetrics) {
        android::record_decode(display.decode_us);
        self.events
            .state
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .display = display;
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        if self.worker.is_some() {
            self.stop();
        }
    }
}

#[derive(Default)]
struct SessionMetrics {
    network: Report,
    media: Option<android::ResultInfo>,
    keyframes: u32,
    reconnects: u32,
    requested_kbps: i32,
}
impl SessionMetrics {
    fn write(&self, reports: &std::path::Path, events: &EventSink, start: Instant, reason: &str) {
        let state = events
            .state
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let (width, height, fps) = state.dimensions;
        let sample = self
            .media
            .as_ref()
            .map(|media| media.sample)
            .unwrap_or_default();
        let packet_loss = |missing: u64| {
            (sample.packets_expected != 0).then(|| {
                (missing.min(sample.packets_expected) as f64 * 100.0)
                    / sample.packets_expected as f64
            })
        };
        let after = sample
            .packets_missing
            .saturating_sub(sample.packets_recovered);
        let elapsed = start.elapsed();
        let report = serde_json::json!({
            "schema": 2, "client_version": env!("CARGO_PKG_VERSION"), "platform": "android",
            "codec": state.codec, "decoder": state.display.decoder, "hardware_decoder": state.display.hardware_decoder,
            "stream_width": width, "stream_height": height, "stream_fps": fps,
            "surface_width": state.display.surface_width, "surface_height": state.display.surface_height,
            "rendered_frames": state.display.rendered_frames, "fps": state.display.rendered_frames as f64 / elapsed.as_secs_f64().max(0.001),
            "decode_ms": state.display.decode_us as f64 / 1000.0, "rtt_ms": sample.rtt_ms,
            "jitter_us": sample.video_jitter_us, "jitter_buffer_ms": sample.max_reorder_wait_ms,
            "packets_expected": sample.packets_expected, "packets_missing": sample.packets_missing,
            "packets_recovered_fec": sample.packets_recovered,
            "loss_before_fec_percent": packet_loss(sample.packets_missing), "loss_after_fec_percent": packet_loss(after),
            "requested_bitrate_kbps": self.requested_kbps, "network": &self.network,
            "idr_requests": self.keyframes, "restorations": state.recovery.restorations(), "reconnects": self.reconnects,
            "end_code": self.media.as_ref().map(|media| media.code), "end_reason": reason, "duration_ms": elapsed.as_millis(),
        });
        let _ = diagnostics::write(reports, "session", &report);
    }
}

async fn run(
    plan: Plan,
    events: &Arc<EventSink>,
    stop: Arc<AtomicBool>,
    lease: Arc<android::Lease>,
    mut cancelled: watch::Receiver<bool>,
    metrics: &mut SessionMetrics,
) -> Result<()> {
    metrics.requested_kbps = plan.options.bitrate_kbps;
    events.target.state("connecting", "Подключение…");
    let host = tokio::select! {
        _ = cancelled.changed() => return Ok(()),
        result = net::verify_profile(&plan.paired.id, &plan.paired.routes, plan.paired.credentials.as_ref()) => result?,
    };
    let host = Arc::new(host);
    let apps = tokio::select! {
        _ = cancelled.changed() => return Ok(()),
        result = host.apps() => result?,
    };
    let app = apps
        .iter()
        .find(|app| app.id == plan.display && app.is_display())
        .ok_or_else(|| io::Error::new(ErrorKind::NotFound, "Экран недоступен"))?;
    let independent = app.is_physical_display() && host.info.independent_displays == Some(1);
    let version = game_stream_version(host.info.appversion.as_deref())?;
    let desktop = host.info.allows_desktop_control();
    if !desktop {
        events.view_only.store(true, Ordering::Release);
        events.target.state("permission_view", "");
    }
    let gamepad = host.info.allows_gamepad();
    let mut attempts = 0;
    loop {
        if *cancelled.borrow() {
            return Ok(());
        }
        let launch_display = events.display.load(Ordering::Acquire);
        let interactive = desktop && !events.view_only.load(Ordering::Acquire);
        let result = tokio::select! {
            _ = cancelled.changed() => return Ok(()),
            result = launch(&host, &plan, launch_display, independent, interactive, gamepad) => result?,
        };
        let (address, rtsp_url) = verified_rtsp_endpoint(&result.url, result.peer)?;
        let channel = independent.then_some(result.channel.clone());
        *events
            .route
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(Arc::new(Route {
            host: host.clone(),
            channel: channel.clone(),
        }));
        let native_events = events.clone();
        let native_stop = stop.clone();
        let native_lease = lease.clone();
        let version = version.clone();
        let options = plan.options;
        let formats = plan.formats;
        let codec_modes = host.info.codec_modes.unwrap_or(1);
        let media = tokio::task::spawn_blocking(move || {
            let input = StreamRequest {
                host: Host {
                    address: &address,
                    peer: result.peer.ip(),
                    app_version: &version,
                    rtsp_url: &rtsp_url,
                    codec_modes,
                },
                mode: VideoMode {
                    width: options.width,
                    height: options.height,
                    fps: options.fps,
                    bitrate_kbps: options.bitrate_kbps,
                },
                key: &result.key,
                iv: &result.iv,
                client_audio: true,
                start_muted: !options.audio,
                audio_layout: AudioLayout::Stereo,
                desktop_control: desktop,
                start_control: interactive,
                gamepad,
                retry_on_startup_loss: attempts != 0,
            };
            android::run(
                &native_lease,
                input,
                formats,
                native_events.clone(),
                &native_stop,
                || native_events.poll(),
            )
        });
        let result = if plan.options.adaptive_network {
            tokio::pin!(media);
            tokio::select! {
                result = &mut media => result??,
                _ = feedback(&host, channel.as_deref(), &mut metrics.network, events) => media.await??,
            }
        } else {
            media.await??
        };
        events
            .route
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .take();
        let code = result.code;
        metrics.keyframes += result.keyframe_requests;
        metrics.media = Some(result);
        if code == 0 || !android::retryable(code) || attempts >= 2 || stop.load(Ordering::Acquire) {
            if code == 0 || stop.load(Ordering::Acquire) {
                return Ok(());
            }
            return Err(io::Error::other(format!("Медиасеанс завершён ({code})")).into());
        }
        events
            .state
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .recovery
            .reconnect();
        events
            .target
            .state("recovering", "Восстановление соединения…");
        let _ = timeout(
            Duration::from_secs(1),
            paired_get(
                &host,
                &format!("/cancel?uniqueid={}", host.client_id.as_str()),
                MAX_STATUS_BYTES,
            ),
        )
        .await;
        tokio::select! {
            _ = cancelled.changed() => return Ok(()),
            _ = sleep(Duration::from_millis(450 * (attempts + 1))) => {},
        }
        attempts += 1;
        metrics.reconnects += 1;
    }
}

struct Launch {
    url: String,
    peer: std::net::SocketAddr,
    key: Zeroizing<[u8; 16]>,
    iv: Zeroizing<[u8; 16]>,
    channel: String,
}

async fn paired_get(host: &VerifiedHost, path: &str, limit: usize) -> Result<Vec<u8>> {
    let (stream, _) = connect_paired(&host.route, &host.connector).await?;
    Ok(request_xml(stream, &host.route, path, limit)
        .await?
        .to_vec())
}

async fn launch(
    host: &VerifiedHost,
    plan: &Plan,
    display: i32,
    independent: bool,
    desktop: bool,
    gamepad: bool,
) -> Result<Launch> {
    let mut key = Zeroizing::new([0; 16]);
    let mut iv = Zeroizing::new([0; 16]);
    let mut id = [0; 16];
    let random = SystemRandom::new();
    random
        .fill(&mut *key)
        .and_then(|_| random.fill(&mut iv[..4]))
        .and_then(|_| random.fill(&mut id))
        .map_err(|_| io::Error::other("Не удалось создать ключ сеанса"))?;
    let channel = pairing::hex(&id);
    let key_id = i32::from_be_bytes([iv[0], iv[1], iv[2], iv[3]]);
    let StreamOptions {
        width, height, fps, ..
    } = plan.options;
    let suffix = beam_media::launch_extension();
    let mut path = Zeroizing::new(format!(
        "/launch?uniqueid={}&uuid={channel}&appid={}&mode={width}x{height}x{fps}&additionalStates=1&sops=0&rikey={}&rikeyid={key_id}&localAudioPlayMode=1&surroundAudioInfo={}&remoteControllersBitmap=0&gcmap=0&gcpersist=0&beamview={}&beamwork={}&beamgamepad={}{suffix}",
        host.client_id.as_str(),
        display,
        pairing::hex(&key[..]),
        AudioLayout::Stereo.launch_info(),
        u8::from(!desktop),
        u8::from(plan.profile != Mode::FullCapture),
        u8::from(gamepad),
    ));
    if independent {
        path.push_str("&beamchannel=");
        path.push_str(&channel);
    }
    let (url, peer) = timeout(Duration::from_secs(18), async {
        let mut delays = [200, 400, 800].into_iter();
        loop {
            let (stream, peer) = connect_paired(&host.route, &host.connector).await?;
            let reply = request_xml(stream, &host.route, &path, launch::MAX_LAUNCH_BYTES).await?;
            match launch::from_xml(std::str::from_utf8(&reply)?) {
                Ok(url) => return Ok((url, peer)),
                Err(error) if error.is::<launch::Busy>() => {
                    let Some(delay) = delays.next() else {
                        return Err(error);
                    };
                    sleep(Duration::from_millis(delay)).await;
                }
                Err(error) => return Err(error),
            }
        }
    })
    .await??;
    Ok(Launch {
        url,
        peer,
        key,
        iv,
        channel,
    })
}

async fn feedback(
    host: &VerifiedHost,
    channel: Option<&str>,
    report: &mut Report,
    events: &EventSink,
) {
    let mut base = format!("/beam/network?uniqueid={}", host.client_id.as_str());
    if let Some(channel) = channel {
        base.push_str("&beamchannel=");
        base.push_str(channel);
    }
    let mut previous = Default::default();
    let mut epoch = String::new();
    let mut interval = Duration::from_secs(1);
    loop {
        sleep(interval).await;
        let sample = android::sample();
        if sample.observed_at.is_none() {
            continue;
        }
        let query = report_query(sample, previous, &epoch, Instant::now());
        let path = format!("{base}&{}", query.as_deref().unwrap_or("hello=1"));
        let response = timeout(
            Duration::from_secs(2),
            paired_get(host, &path, MAX_STATUS_BYTES),
        )
        .await;
        let Ok(Ok(bytes)) = response else {
            interval = Duration::from_secs(2);
            continue;
        };
        let reply = std::str::from_utf8(&bytes)
            .ok()
            .and_then(|xml| NetworkReply::from_xml(xml).ok());
        let Some(reply) = reply.filter(|reply| reply.code == 200 && reply.network_version == 1)
        else {
            break;
        };
        if reply.network_ready == 0 {
            epoch.clear();
            continue;
        }
        if reply.network_supported != 1 || !reply.valid_epoch() {
            break;
        }
        epoch = reply.network_epoch;
        interval = if reply.network_policy_revision >= 22 {
            Duration::from_millis(550)
        } else {
            Duration::from_secs(1)
        };
        previous = sample;
        report.samples += u32::from(query.is_some());
        if report.budget_kbps > 0 && reply.network_budget_kbps > 0 {
            report.budget_reductions += u32::from(reply.network_budget_kbps < report.budget_kbps);
            report.budget_increases += u32::from(reply.network_budget_kbps > report.budget_kbps);
        }
        report.active = reply.network_active == 1;
        report.budget_kbps = reply.network_budget_kbps;
        report.target_kbps = reply.network_target_kbps;
        report.encoder_kbps = reply.network_video_kbps;
        report.output_kbps = reply.network_encoder_output_kbps;
        report.fec_percent = reply.network_fec_percent;
        report.fps_limit = reply.network_fps_limit;
        let mut live = events
            .network
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        live.output = report.output_kbps;
        live.active = report.active;
    }
}
