#[derive(Default)]
#[repr(C)]
struct Sample {
    decoded: u32,
    width: u32,
    height: u32,
    hardware: u32,
}

unsafe extern "C" {
    fn beam_available_video_formats() -> i32;
    fn beam_decoder_create(formats: i32) -> *mut c_void;
    fn beam_decoder_negotiated(decoder: *const c_void) -> i32;
    fn beam_decoder_is_hardware(decoder: *const c_void) -> bool;
    fn beam_decoder_free(decoder: *mut c_void);
    fn beam_decoder_use_software(decoder: *mut c_void) -> bool;
    fn beam_decode_frame(
        decoder: *mut c_void,
        data: *const u8,
        length: i32,
        keyframe: bool,
        sample: *mut Sample,
        frame: *mut *mut c_void,
    ) -> i32;
    fn beam_frame_free(frame: *mut c_void);
}


pub struct Decoder {
    handle: NonNull<c_void>,
    hardware_enabled: bool,
}

#[cfg(feature = "windows-viewer")]
// FFmpeg does not bind this context to the creating thread. The receiver has
// exclusive access through &mut Decoder, including for every native decode call.
unsafe impl Send for Decoder {}

struct Frame(NonNull<c_void>);

#[cfg(feature = "windows-viewer")]
// The AVFrame owns references to its immutable decoded planes. Moving the
// reference to the presentation thread neither changes nor copies those planes.
unsafe impl Send for Frame {}

impl Drop for Frame {
    fn drop(&mut self) {
        unsafe { beam_frame_free(self.0.as_ptr()) }
    }
}

#[derive(Clone, Copy)]
pub struct Metrics {
    pub codec: VideoCodec,
    pub native_started: Instant,
    pub startup: Duration,
    pub startup_timings: StartupTimings,
    pub receive_crypto: MediaCryptoStats,
    pub audio_recovered: u32,
    pub video_recovered: u32,
    pub video_queue: VideoQueueStats,
    pub first_frame: Duration,
    pub receive_time: Duration,
    pub received: u64,
    pub decoded: u64,
    pub gaps: u64,
    pub decode_errors: u64,
    pub last_decode_error: Option<i32>,
    pub hardware_frames: u64,
    pub last_frame_hardware: bool,
    pub decoder_fallbacks: u64,
    pub bytes: u64,
    pub decode_us: u64,
    pub host_time_us: u64,
    pub host_time_samples: u64,
    pub assembly_time_us: u64,
    #[cfg(feature = "windows-viewer")]
    pub(crate) last_frame_timing: Option<viewer::telemetry::FrameTiming>,
    #[cfg(feature = "windows-viewer")]
    pub(crate) last_decode_call_us: u64,
    pub size: (u32, u32),
    pub rtt: Option<(u32, u32)>,
}

impl Decoder {
    pub fn new(preferred: VideoCodec, server_modes: i32) -> Result<Self> {
        let available = unsafe { beam_available_video_formats() };
        let formats = preferred.allowed_formats(server_modes, available);
        if formats == 0 {
            return Err(Error::other(format!(
                "РЎРµСЂРІРµСЂ Рё РєР»РёРµРЅС‚ РЅРµ РїРѕРґРґРµСЂР¶РёРІР°СЋС‚ РѕР±С‰РёР№ РєРѕРґРµРє РґР»СЏ СЂРµР¶РёРјР° {}",
                preferred.name()
            )));
        }
        // Moonlight's C transport has process-wide connection state.
        if IN_USE.swap(true, Ordering::AcqRel) {
            return Err(Error::other("Moonlight transport is already in use"));
        }
        match NonNull::new(unsafe { beam_decoder_create(formats) }) {
            Some(decoder) => {
                transport::reset();
                Ok(Self {
                    handle: decoder,
                    hardware_enabled: false,
                })
            }
            None => {
                IN_USE.store(false, Ordering::Release);
                Err(Error::other(
                    "РќРµ СѓРґР°Р»РѕСЃСЊ СЃРѕР·РґР°С‚СЊ РІРёРґРµРѕРґРµРєРѕРґРµСЂ",
                ))
            }
        }
    }

    pub fn run(mut self, request: StreamRequest<'_>, duration: Duration) -> Result<Metrics> {
        self.run_session(request, Some(duration), None, None)?
            .ok_or_else(|| Error::other("video probe ended before the first frame"))
    }

    fn run_session(
        &mut self,
        request: StreamRequest<'_>,
        duration: Option<Duration>,
        frame_sink: Option<&mut dyn FnMut(Frame, &Metrics)>,
        software_requested: Option<&AtomicBool>,
    ) -> Result<Option<Metrics>> {
        let StreamRequest {
            host,
            mode,
            key,
            iv,
            client_audio,
            #[cfg(feature = "windows-viewer")]
            start_muted,
            audio_layout,
            desktop_control,
            start_control,
            gamepad,
            retry_on_startup_loss,
            ..
        } = request;
        let (packet_size, network_mode) = network_parameters(host.peer);
        let request = Connection {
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
        let begin = Instant::now();
        #[cfg(feature = "windows-viewer")]
        if client_audio {
            audio::start_volume(if start_muted { 0 } else { 100 });
        }
        let connection = with_watchdog(
            Duration::from_secs(35),
            || transport::interrupt(),
            || {
                // The host strings remain alive until after ActiveConnection is dropped.
                unsafe { transport::connect(&request, self.handle.as_ptr(), start_control) }
            },
        )?;
        let active = match connection {
            Ok(active) => active,
            Err(code) => {
                if transport::cancelled() {
                    return Ok(None);
                }
                if code == video_stream::NO_FRAME {
                    return Err(connection_ended(code));
                }
                let stage = transport::failed_stage();
                let timing = transport::startup_timings()
                    .stages()
                    .map(|(name, elapsed)| format!("{name}: {} ms", elapsed.as_millis()))
                    .collect::<Vec<_>>()
                    .join(", ");
                return Err(Error::other(SessionStartup {
                    stage,
                    code,
                    timing,
                }));
            }
        };
        let codec =
            VideoCodec::from_format(unsafe { beam_decoder_negotiated(self.handle.as_ptr()) })
                .ok_or_else(|| {
                    Error::other(
                        "РЎРµСЂРІРµСЂ РІС‹Р±СЂР°Р» РЅРµРёР·РІРµСЃС‚РЅС‹Р№ РІРёРґРµРѕРєРѕРґРµРє",
                    )
                })?;
        self.hardware_enabled = unsafe { beam_decoder_is_hardware(self.handle.as_ptr()) };
        let start = Instant::now();
        if transport::cancelled() {
            return Ok(None);
        }
        let receive = || {
            self.receive(
                codec,
                begin,
                start,
                duration,
                frame_sink,
                software_requested,
            )
        };
        let result = match duration {
            Some(duration) => with_watchdog(duration, video_packet::wake, receive)?,
            None => receive(),
        };
        drop(active);
        result.map(|metrics| {
            metrics.map(|mut metrics| {
                metrics.receive_crypto = packet_crypto::stats();
                metrics.audio_recovered = audio_stream::recovered();
                metrics.video_recovered = video_stream::recovered();
                metrics
            })
        })
    }

    fn receive(
        &mut self,
        codec: VideoCodec,
        begin: Instant,
        start: Instant,
        duration: Option<Duration>,
        mut frame_sink: Option<&mut dyn FnMut(Frame, &Metrics)>,
        software_requested: Option<&AtomicBool>,
    ) -> Result<Option<Metrics>> {
        let mut metrics = Metrics {
            codec,
            native_started: begin,
            startup: start - begin,
            startup_timings: transport::startup_timings(),
            receive_crypto: MediaCryptoStats::default(),
            audio_recovered: 0,
            video_recovered: 0,
            video_queue: VideoQueueStats::default(),
            first_frame: Duration::ZERO,
            receive_time: Duration::ZERO,
            received: 0,
            decoded: 0,
            gaps: 0,
            decode_errors: 0,
            last_decode_error: None,
            hardware_frames: 0,
            last_frame_hardware: false,
            decoder_fallbacks: 0,
            bytes: 0,
            decode_us: 0,
            host_time_us: 0,
            host_time_samples: 0,
            assembly_time_us: 0,
            #[cfg(feature = "windows-viewer")]
            last_frame_timing: None,
            #[cfg(feature = "windows-viewer")]
            last_decode_call_us: 0,
            size: (0, 0),
            rtt: None,
        };
        let mut previous: Option<u32> = None;
        let mut consecutive_errors = 0_u8;
        let mut awaiting_keyframe = false;
        let mut compressed = Vec::new();
        let mut previous_decode = (start, 0, 0);
        let queue = video_packet::current()
            .ok_or_else(|| Error::other("Video queue was not initialized"))?;
        while duration.is_none_or(|duration| start.elapsed() < duration) {
            let code = transport::termination();
            if code == 0 {
                break;
            }
            if code != i32::MAX {
                return Err(connection_ended(code));
            }
            let mut sample = Sample::default();
            if self.hardware_enabled
                && (consecutive_errors >= 3
                    || software_requested.is_some_and(|request| request.load(Ordering::Acquire)))
            {
                if !unsafe { beam_decoder_use_software(self.handle.as_ptr()) } {
                    return Err(Error::other(
                        "РќРµ СѓРґР°Р»РѕСЃСЊ РїРµСЂРµР№С‚Рё РЅР° РїСЂРѕРіСЂР°РјРјРЅС‹Р№ РґРµРєРѕРґРµСЂ",
                    ));
                }
                self.hardware_enabled = false;
                awaiting_keyframe = true;
                control_recovery::LiRequestIdrFrame();
                metrics.decoder_fallbacks += 1;
            }
            let mut frame = ptr::null_mut();
            let output = if frame_sink.is_some() {
                &mut frame
            } else {
                ptr::null_mut()
            };
            let Some(mut unit) = queue.wait() else {
                break;
            };
            let sequence = unit.sequence();
            if let Some(last) = previous {
                let distance = sequence.wrapping_sub(last);
                if distance < (1 << 31) {
                    metrics.gaps += u64::from(distance.saturating_sub(1));
                }
            }
            previous = Some(sequence);
            metrics.received += 1;
            metrics.bytes += u64::from(unit.length());
            let host_time = unit.host_time_us();
            metrics.host_time_us += host_time;
            metrics.host_time_samples += u64::from(host_time != 0);
            metrics.assembly_time_us += unit.assembly_time_us();
            if awaiting_keyframe && !unit.keyframe() {
                unit.accept();
                continue;
            }
            awaiting_keyframe = false;
            let decode_begin = Instant::now();
            let (data, length) = unit
                .assemble(&mut compressed)
                .map_or((ptr::null(), 0), |bytes| {
                    (bytes.as_ptr(), bytes.len() as i32)
                });
            #[cfg(feature = "windows-viewer")]
            let call_started = Instant::now();
            let result = unsafe {
                beam_decode_frame(
                    self.handle.as_ptr(),
                    data,
                    length,
                    unit.keyframe(),
                    &mut sample,
                    output,
                )
            };
            metrics.decode_us += decode_begin.elapsed().as_micros() as u64;
            if decode_begin.duration_since(previous_decode.0) >= Duration::from_millis(500) {
                let decode_us = (metrics.decode_us - previous_decode.1)
                    / (metrics.received - previous_decode.2).max(1);
                network_observation::record_decode(decode_us);
                previous_decode = (decode_begin, metrics.decode_us, metrics.received);
            }
            let result = if sample.decoded > 0 && frame_sink.is_some() && frame.is_null() {
                sample.decoded = 0;
                DECODE_NO_FRAME
            } else {
                result
            };
            if result == 0 {
                unit.accept();
            } else {
                // Dropping the rejected unit invalidates queued references and requests an IDR.
                awaiting_keyframe = true;
                metrics.last_decode_error = Some(result);
            }
            #[cfg(feature = "windows-viewer")]
            if sample.decoded > 0 {
                let decoded_at = Instant::now();
                metrics.last_decode_call_us =
                    decoded_at.duration_since(call_started).as_micros() as u64;
                metrics.last_frame_timing = Some(viewer::telemetry::FrameTiming {
                    host_us: host_time,
                    assembly_us: unit.assembly_time_us(),
                    decode_queue_us: unit.decode_queue_age_us(call_started),
                    arrival_age_us: unit.arrival_age_us(decoded_at),
                    decoded_at,
                });
            }
            drop(unit);
            if sample.decoded > 0 {
                if metrics.decoded == 0 {
                    metrics.first_frame = begin.elapsed();
                }
                metrics.size = (sample.width, sample.height);
                metrics.last_frame_hardware = sample.hardware != 0;
            }
            metrics.decoded += u64::from(sample.decoded);
            metrics.decode_errors += u64::from(result != 0);
            metrics.hardware_frames += u64::from(sample.hardware != 0) * u64::from(sample.decoded);
            consecutive_errors = if result == 0 {
                0
            } else {
                consecutive_errors.saturating_add(1)
            };
            if let Some(sink) = &mut frame_sink
                && sample.decoded > 0
            {
                if let Some(frame) = NonNull::new(frame) {
                    sink(Frame(frame), &metrics);
                }
            }
        }
        let code = transport::termination();
        if code != i32::MAX && code != 0 {
            return Err(connection_ended(code));
        }
        if metrics.decoded == 0 {
            if transport::cancelled() || code == 0 {
                return Ok(None);
            }
            return Err(Error::other(format!(
                "no decoded video ({} received, {} decode errors)",
                metrics.received, metrics.decode_errors
            )));
        }
        metrics.receive_time = start.elapsed();
        metrics.rtt = transport::running_rtt();
        metrics.video_queue = queue.stats();
        Ok(Some(metrics))
    }
}

impl Drop for Decoder {
    fn drop(&mut self) {
        unsafe { beam_decoder_free(self.handle.as_ptr()) }
        IN_USE.store(false, Ordering::Release);
    }
}

