use beam_client_core::session::{game_stream_version, verified_rtsp_endpoint};
use std::{
    ffi::CString,
    fmt::Write,
    io::{Error, ErrorKind},
    path::Path,
    time::{Duration, Instant},
};

#[cfg(feature = "viewer")]
use beam_media::viewer::{Window, WindowOptions};
use beam_media::{AudioLayout, Decoder, Host, Metrics, StreamRequest, VideoCodec, VideoMode};
#[cfg(test)]
use beam_protocol::ServerInfo;
use beam_protocol::{Result, launch};
use ring::rand::{SecureRandom, SystemRandom};
use tokio::time::{sleep, timeout};
use zeroize::Zeroizing;

use crate::{ProfileSource, connect_paired, probe_saved, request_xml};

pub(crate) use beam_client_core::quality::StreamProfile;
use beam_client_core::quality::{Recommendation, Recovery, matching_session_recommendation};
#[cfg(test)]
use beam_client_core::quality::{SLOW_LOCAL_RESPONSE, parse_profile};

pub const USAGE: &str = "beam-rust-client video-probe <id-or-name> <screen-id> [--ini <Beam.ini> | --profile <file>] [--seconds <1..600>] [--size <WIDTHxHEIGHT>] [--fps <15..120>] [--bitrate <1000..50000 kbps>] [--codec <h264|hevc|av1>] [--server-profile <auto|weak-link>]";
#[cfg(feature = "viewer")]
pub const VIEW_USAGE: &str = "beam-rust-client view <id-or-name> <screen-id> [--ini <Beam.ini> | --profile <file>] [--seconds <1..600>] [--size <WIDTHxHEIGHT>] [--fps <15..120>] [--bitrate <1000..50000 kbps>] [--codec <h264|hevc|av1>] [--server-profile <auto|weak-link>] [--audio [--audio-layout <stereo|5.1|7.1>]] [--control] [--full-capture] [--fullscreen] [--pip | --pip-screen <1..9>] [--software-decoding] [--fixed-bitrate] [--network-trace]";

#[derive(Clone, Copy)]
pub enum Command {
    Probe,
    #[cfg(feature = "viewer")]
    View,
}

pub async fn run(args: &[String], command: Command) -> Result<()> {
    let start = Instant::now();
    let mut recovery = None;
    let result = run_attempt(args, command, start, None, false, &mut recovery).await;
    if let Err(error) = &result {
        let failure = classify(error.as_ref());
        #[cfg(windows)]
        record_failure("session", error.as_ref());
        #[cfg(feature = "viewer")]
        let primary = matches!(command, Command::View)
            && !args
                .iter()
                .any(|arg| matches!(arg.as_str(), "--parent-channel" | "--pip-feed"));
        #[cfg(not(feature = "viewer"))]
        let primary = false;
        if !(failure == Failure::FirstFrame && (primary || recovery.is_some())
            || failure == Failure::TransientLink && primary)
        {
            return result;
        }
        #[cfg(all(windows, feature = "viewer"))]
        if crate::launch_progress::enabled() {
            crate::launch_progress::report(crate::launch_progress::Stage::Retry);
        }
        sleep(Duration::from_millis(350)).await;
        let profile = if failure == Failure::FirstFrame {
            recovery
        } else {
            None
        };
        let retry = run_attempt(args, command, start, profile, true, &mut None).await;
        #[cfg(windows)]
        if let Err(error) = &retry {
            record_failure("session_retry", error.as_ref());
        }
        return retry;
    }
    result
}

#[derive(Debug, PartialEq, Eq)]
enum Failure {
    FirstFrame,
    TransientLink,
    Final,
}

fn classify(error: &(dyn std::error::Error + 'static)) -> Failure {
    let inner = error
        .downcast_ref::<Error>()
        .and_then(Error::get_ref)
        .map_or(error, |cause| cause as &(dyn std::error::Error + 'static));
    let startup = inner.downcast_ref::<beam_media::SessionStartup>();
    if inner.is::<beam_media::MissingFirstVideoFrame>() {
        return Failure::FirstFrame;
    }
    if inner
        .downcast_ref::<beam_media::SessionEnd>()
        .is_some_and(beam_media::SessionEnd::retryable)
        || startup.is_some_and(|startup| beam_media::SessionEnd(startup.code).retryable())
    {
        return Failure::TransientLink;
    }
    Failure::Final
}

#[cfg(windows)]
fn record_failure(stage: &str, error: &(dyn std::error::Error + 'static)) {
    let inner = error
        .downcast_ref::<Error>()
        .and_then(Error::get_ref)
        .map_or(error, |cause| cause as &(dyn std::error::Error + 'static));
    let code = if inner.is::<beam_media::MissingFirstVideoFrame>() {
        Some(-101)
    } else {
        inner
            .downcast_ref::<beam_media::SessionEnd>()
            .map(|end| end.0)
            .or_else(|| error.downcast_ref::<Error>().and_then(Error::raw_os_error))
    };
    #[cfg(feature = "viewer")]
    let code = code.or_else(|| {
        inner
            .downcast_ref::<beam_media::viewer::GraphicsFailure>()
            .and_then(|fail| fail.hresult)
    });
    let network = beam_media::network_observation();
    let startup = inner.downcast_ref::<beam_media::SessionStartup>();
    let code = code.or_else(|| startup.map(|failure| failure.code));
    crate::diagnostics::failure_details(
        stage,
        code,
        &error.to_string(),
        serde_json::json!({
            "native_startup_stage": startup.map(|failure| failure.stage),
            "video_frames_received": network.received, "video_frames_lost": network.lost,
            "video_packets_expected": network.packets_expected, "video_packets_missing": network.packets_missing,
            "rtt_ms": (network.rtt_ms > 0).then_some(network.rtt_ms),
            "decoder_us": (network.decode_us > 0).then_some(network.decode_us),
            "video_jitter_us": network.video_jitter_us,
            "max_reorder_wait_ms": network.max_reorder_wait_ms,
        }),
    );
}

async fn run_attempt(
    args: &[String],
    command: Command,
    start: Instant,
    recovery: Option<Recovery>,
    reconnecting: bool,
    retry: &mut Option<Recovery>,
) -> Result<()> {
    let usage = match command {
        Command::Probe => USAGE,
        #[cfg(feature = "viewer")]
        Command::View => VIEW_USAGE,
    };
    let [selector, screen, options @ ..] = args else {
        return Err(invalid(usage).into());
    };
    let screen: i32 = screen.parse()?;
    let mut mode = VideoMode {
        width: 1280,
        height: 720,
        fps: 60,
        bitrate_kbps: 10_000,
    };
    let mut seconds = None;
    let mut preferred_codec = VideoCodec::default();
    let mut stream_profile = StreamProfile::Manual;
    let mut manual_bitrate = false;
    #[cfg(feature = "viewer")]
    let mut clipboard_enabled = false;
    let mut source = None;
    let mut client_audio = false;
    let mut start_muted = false;
    let mut audio_layout = None;
    let mut wants_control = false;
    let mut full_capture = false;
    #[cfg(feature = "viewer")]
    let mut hardware = true;
    #[cfg(feature = "viewer")]
    let mut fullscreen = false;
    #[cfg(feature = "viewer")]
    let mut adaptive_network = true;
    #[cfg(feature = "viewer")]
    let mut trace_network = false;
    #[cfg(not(feature = "viewer"))]
    let adaptive_network = false;
    #[cfg(feature = "viewer")]
    let mut start_pip = None;
    #[cfg(feature = "viewer")]
    let mut pip_feed = false;
    #[cfg(feature = "viewer")]
    let mut window_drop = None;
    let mut parent_channel: Option<&str> = None;
    let interactive = match command {
        Command::Probe => false,
        #[cfg(feature = "viewer")]
        Command::View => true,
    };
    let mut options = options.iter();
    while let Some(flag) = options.next() {
        #[cfg(feature = "viewer")]
        if flag == "--clipboard" && interactive {
            clipboard_enabled = true;
            continue;
        }
        if flag == "--manual-bitrate" && interactive {
            manual_bitrate = true;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--network-trace" && interactive {
            trace_network = true;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--fixed-bitrate" && interactive {
            adaptive_network = false;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--software-decoding" && interactive {
            hardware = false;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--fullscreen" && interactive {
            fullscreen = true;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--pip-feed" && interactive {
            pip_feed = true;
            continue;
        }
        #[cfg(feature = "viewer")]
        if flag == "--pip" && interactive {
            start_pip = Some(0);
            continue;
        }
        if matches!(
            flag.as_str(),
            "--audio" | "--start-muted" | "--control" | "--full-capture"
        ) {
            if !interactive {
                return Err(invalid(usage).into());
            }
            client_audio |= matches!(flag.as_str(), "--audio" | "--start-muted");
            start_muted |= flag == "--start-muted";
            wants_control |= flag == "--control";
            full_capture |= flag == "--full-capture";
            continue;
        }
        let value = options.next().ok_or_else(|| invalid(usage))?;
        match flag.as_str() {
            "--ini" if source.is_none() => source = Some(ProfileSource::Qt(Some(Path::new(value)))),
            #[cfg(windows)]
            "--profile" if source.is_none() => {
                source = Some(ProfileSource::Native(Path::new(value)))
            }
            "--size" => {
                let (width, height) = value.split_once('x').ok_or_else(|| invalid(usage))?;
                mode.width = width.parse()?;
                mode.height = height.parse()?;
            }
            "--seconds" => seconds = Some(value.parse()?),
            "--fps" => mode.fps = value.parse()?,
            "--bitrate" => mode.bitrate_kbps = value.parse()?,
            "--server-profile" => {
                stream_profile = match value.as_str() {
                    "auto" => StreamProfile::Auto,
                    "weak-link" => StreamProfile::WeakLink,
                    _ => return Err(invalid("Укажите профиль auto или weak-link").into()),
                };
            }
            "--audio-layout" if interactive => {
                audio_layout = Some(
                    AudioLayout::ALL
                        .into_iter()
                        .find(|layout| layout.argument() == value)
                        .ok_or_else(|| invalid("Укажите stereo, 5.1 или 7.1"))?,
                );
            }
            "--codec" => {
                preferred_codec = match value.as_str() {
                    "h264" => VideoCodec::H264,
                    "hevc" => VideoCodec::Hevc,
                    "av1" => VideoCodec::Av1,
                    _ => return Err(invalid("Укажите h264, hevc или av1").into()),
                };
            }
            #[cfg(feature = "viewer")]
            "--pip-screen" if interactive => {
                let number = value.parse::<u8>()?;
                if !(1..=9).contains(&number) {
                    return Err(invalid("BeamPiP принимает номер экрана от 1 до 9").into());
                }
                start_pip = Some(number);
            }
            #[cfg(feature = "viewer")]
            "--window-drop" if interactive && window_drop.is_none() => {
                let (x, y) = value.split_once(',').ok_or_else(|| invalid(usage))?;
                window_drop = Some(beam_media::viewer::DesktopPoint {
                    x: x.parse()?,
                    y: y.parse()?,
                });
            }
            "--parent-channel"
                if interactive && parent_channel.is_none() && valid_channel(value) =>
            {
                parent_channel = Some(value)
            }
            _ => return Err(invalid(usage).into()),
        }
    }
    #[cfg(feature = "viewer")]
    if pip_feed {
        if parent_channel.is_none() {
            return Err(invalid("BeamPiP требует основной сеанс").into());
        }
        mode = VideoMode {
            width: beam_media::viewer::PREVIEW_WIDTH,
            height: beam_media::viewer::PREVIEW_HEIGHT,
            fps: 15,
            bitrate_kbps: 1_500,
        };
        preferred_codec = VideoCodec::H264;
    }
    #[cfg(feature = "viewer")]
    if window_drop.is_some() && (parent_channel.is_none() || pip_feed) {
        return Err(invalid(usage).into());
    }
    if !supported_mode(&mode) || seconds.is_some_and(|seconds| !(1..=600).contains(&seconds)) {
        return Err(invalid("Допустимы чётные размеры от 320×240 до 1920×1080, 15–120 FPS, 1000–50000 кбит/с и 1–600 секунд").into());
    }
    if parent_channel.is_some() && (wants_control || client_audio || full_capture) {
        return Err(invalid("Вспомогательный экран использует просмотр без звука").into());
    }
    if audio_layout.is_some() && !client_audio {
        return Err(invalid("Выбор формата требует включённого звука (--audio)").into());
    }
    let audio_layout = audio_layout.unwrap_or_default();
    #[cfg(feature = "viewer")]
    let parent_gone = parent_channel.map(|_| crate::session::watch_parent());

    let source = source.unwrap_or(ProfileSource::Qt(None));
    #[cfg(all(windows, feature = "viewer"))]
    let report_launch =
        interactive && parent_channel.is_none() && crate::launch_progress::enabled();
    #[cfg(all(windows, feature = "viewer"))]
    let allow_session_toggle = report_launch;
    #[cfg(not(all(windows, feature = "viewer")))]
    let allow_session_toggle = false;
    #[cfg(all(windows, feature = "viewer"))]
    if report_launch {
        crate::launch_progress::report(crate::launch_progress::Stage::Verify);
    }
    let host = probe_saved(selector, source).await?;
    if host.info.beam_server != Some(1) || host.info.discovery_only == Some(1) {
        return Err(invalid("Для просмотра нужен Beam Server с поддержкой трансляции").into());
    }
    #[cfg(all(windows, feature = "viewer"))]
    let host_quality = report_launch && crate::launch_progress::exclusive_window();
    #[cfg(not(all(windows, feature = "viewer")))]
    let host_quality = false;
    #[cfg(feature = "viewer")]
    let requested_bitrate_kbps = mode.bitrate_kbps;
    let mut server_recommended = recovery.is_some() && stream_profile != StreamProfile::Manual;
    let mut adaptive_ceiling = recovery.map(|recovery| recovery.ceiling_kbps);
    let profile_name = if let Some(recovery) = recovery {
        mode = recovery.mode;
        println!(
            "Повтор на слабом канале · {} × {} · {} FPS · старт {} кбит/с",
            mode.width, mode.height, mode.fps, mode.bitrate_kbps
        );
        "Восстановление"
    } else if host_quality {
        if let Some(bitrate) = StreamProfile::Auto
            .recommend(&host.info, host.peer.ip(), host.response_time)
            .and_then(|hint| matching_session_recommendation(mode, hint.mode, manual_bitrate))
        {
            mode.bitrate_kbps = bitrate;
            server_recommended = true;
        }
        if server_recommended {
            "Параметры сервера"
        } else {
            "Параметры клиента"
        }
    } else if parent_channel.is_none() && stream_profile != StreamProfile::Manual {
        if let Some(Recommendation {
            name,
            mode: selected,
            start_kbps,
        }) = stream_profile.recommend(&host.info, host.peer.ip(), host.response_time)
        {
            mode = selected;
            server_recommended = true;
            if interactive && adaptive_network {
                *retry = Recovery::for_mode(mode);
                if let Some(start_kbps) = start_kbps {
                    adaptive_ceiling = Some(mode.bitrate_kbps);
                    mode.bitrate_kbps = start_kbps;
                }
            }
            println!(
                "Профиль сервера «{name}» · {} × {} · {} FPS · {} кбит/с",
                selected.width, selected.height, selected.fps, selected.bitrate_kbps
            );
            if adaptive_ceiling.is_some() {
                println!("Мягкий старт · {} кбит/с", mode.bitrate_kbps);
            }
            name
        } else {
            println!("Профиль сервера недоступен. Используются сохранённые параметры.");
            "Ручной (резерв)"
        }
    } else {
        "Ручной"
    };
    let independent = host.info.independent_displays == Some(1);
    let app_version = game_stream_version(host.info.appversion.as_deref())?;
    let codec_modes = host.info.codec_modes.unwrap_or(VideoCodec::H264 as i32);
    let apps = host.apps().await?;
    let selected = apps
        .iter()
        .find(|app| app.id == screen && app.is_display())
        .ok_or_else(|| invalid("Выберите ID доступного экрана из команды apps"))?;
    let physical = selected.is_physical_display();
    if !physical && (!interactive || parent_channel.is_some()) {
        return Err(invalid("Для этого режима нужен физический экран").into());
    }
    check_session_availability(
        host.info.active_sessions,
        interactive,
        independent && physical,
        parent_channel.is_some(),
    )?;
    // The launcher choice gates local input. The verified account grants the
    // transport capability so enabling the keyboard never needs a reconnect.
    let desktop_control =
        (wants_control || allow_session_toggle) && host.info.allows_desktop_control();
    let start_control = wants_control && desktop_control;
    let gamepad = interactive && parent_channel.is_none() && host.info.allows_gamepad();
    if wants_control && !desktop_control {
        println!("Сервер разрешил только просмотр. Клавиатура и мышь отключены.");
    }

    let decoder = Decoder::new(preferred_codec, codec_modes)?;
    #[cfg(feature = "viewer")]
    let window = match command {
        Command::View if !pip_feed => Some(Window::new(
            CString::new(format!("{} - Beam", host.info.hostname))?,
            WindowOptions {
                audio: client_audio,
                gamepad,
                full_capture,
                fullscreen: fullscreen && parent_channel.is_none(),
                hardware,
                initial_size: if parent_channel.is_none() {
                    (mode.width, mode.height)
                } else {
                    (960, 540)
                },
            },
        )?),
        Command::Probe | Command::View => None,
    };
    #[cfg(feature = "viewer")]
    if let (Some(window), Some(point)) = (&window, window_drop) {
        window.place_at_drop(point);
    }
    let rng = SystemRandom::new();
    let mut key = Zeroizing::new([0; 16]);
    let mut iv = Zeroizing::new([0; 16]);
    let mut session_id = [0; 16];
    rng.fill(&mut *key)
        .and_then(|_| rng.fill(&mut iv[..4]))
        .and_then(|_| rng.fill(&mut session_id))
        .map_err(|_| Error::other("could not generate session keys"))?;
    let session_id = hex(&session_id);
    let input_key = Zeroizing::new(hex(&key[..]));
    let input_key_id = i32::from_be_bytes([iv[0], iv[1], iv[2], iv[3]]);
    let VideoMode {
        width, height, fps, ..
    } = mode;
    let view_only = u8::from(!desktop_control);
    let gamepad_flag = u8::from(gamepad);
    let work = u8::from(!full_capture);
    let surround_audio_info = audio_layout.launch_info();
    let mut path = Zeroizing::new(format!(
        "/launch?uniqueid={}&uuid={session_id}&appid={screen}&mode={width}x{height}x{fps}&additionalStates=1&sops=0&rikey={}&rikeyid={input_key_id}&localAudioPlayMode=1&surroundAudioInfo={surround_audio_info}&remoteControllersBitmap=0&gcmap=0&gcpersist=0&beamview={view_only}&beamwork={work}&beamgamepad={gamepad_flag}{}",
        &*host.client_id,
        &*input_key,
        beam_media::launch_extension(),
    ));
    drop(input_key);
    if independent && physical {
        write!(path, "&beamchannel={session_id}")?;
    }
    if let Some(parent) = parent_channel {
        write!(path, "&beamparent={parent}")?;
    }
    if let Some(ceiling) = adaptive_ceiling {
        write!(path, "&beamrecoverykbps={ceiling}")?;
    }
    // A transport failure can arrive after the host accepted the launch.
    // Retry only after the paired server explicitly confirms it rejected it.
    #[cfg(all(windows, feature = "viewer"))]
    if report_launch {
        crate::launch_progress::report(crate::launch_progress::Stage::Launch);
    }
    let (url, peer) = timeout(
        Duration::from_secs(if reconnecting { 12 } else { 60 }),
        async {
            let mut delays = [200, 400, 800, 800].into_iter().map(Duration::from_millis);
            loop {
                let (stream, peer) = connect_paired(&host.route, &host.connector).await?;
                let bytes =
                    request_xml(stream, &host.route, &path, launch::MAX_LAUNCH_BYTES).await?;
                match launch::from_xml(std::str::from_utf8(&bytes)?) {
                    Ok(url) => return Ok((url, peer)),
                    Err(error) if error.is::<launch::Busy>() => {
                        let Some(delay) = delays.next() else {
                            return Err(error);
                        };
                        sleep(delay).await;
                    }
                    Err(error) => return Err(error),
                }
            }
        },
    )
    .await??;
    drop(path);
    let (address, rtsp_url) = verified_rtsp_endpoint(&url, peer)?;
    #[cfg(feature = "viewer")]
    let before_native = start.elapsed();
    let request = StreamRequest {
        host: Host {
            address: &address,
            peer: peer.ip(),
            app_version: &app_version,
            rtsp_url: &rtsp_url,
            codec_modes,
        },
        mode,
        key: &key,
        iv: &iv,
        client_audio,
        start_muted,
        audio_layout,
        desktop_control,
        start_control,
        gamepad,
        retry_on_startup_loss: retry.is_some(),
    };
    #[cfg(feature = "viewer")]
    if pip_feed {
        let parent = parent_gone
            .as_ref()
            .ok_or_else(|| invalid("BeamPiP без основного сеанса"))?;
        return Ok(beam_media::viewer::run_preview(decoder, request, parent)?);
    }
    #[cfg(feature = "viewer")]
    if let Some(window) = window {
        let drawing_allowed = parent_channel.is_none() && host.info.allows_drawing(full_capture);
        let channel = (independent && physical).then_some(session_id.as_str());
        let network = if adaptive_network && parent_channel.is_none() {
            crate::session::network::Feedback::start(&host, channel, trace_network).ok()
        } else {
            None
        };
        let mut control = crate::session::Control::new(
            selector,
            source,
            host,
            apps,
            screen,
            (independent && physical).then_some(session_id),
            parent_gone,
            start_pip.filter(|_| parent_channel.is_none()),
            drawing_allowed,
            clipboard_enabled && desktop_control && parent_channel.is_none(),
            hardware,
            preferred_codec,
        );
        #[cfg(all(windows, feature = "viewer"))]
        if report_launch {
            control.report_launch(true);
            crate::launch_progress::report(crate::launch_progress::Stage::Video);
        }
        control.set_adaptation(
            network
                .as_ref()
                .map(crate::session::network::Feedback::live),
        );
        let presentation = window.run(
            decoder,
            request,
            seconds.map(Duration::from_secs),
            Some(&mut control),
            crate::session::load_overlay(),
            profile_name,
        );
        control.stop_clipboard();
        let result = presentation.inspect_err(|error| {
            #[cfg(windows)]
            record_failure("display_or_decoder", error);
        })?;
        let adaptation = network.map(crate::session::network::Feedback::finish);
        if let Some(report) = adaptation.as_ref() {
            println!(
                "Адаптация сети · {} отчётов · бюджет {} кбит/с · энкодер {} кбит/с · {}",
                report.samples,
                report.budget_kbps,
                report.encoder_kbps,
                if report.active {
                    "активна"
                } else {
                    "ожидание"
                },
            );
        }
        println!(
            "Вывод {} · {} кадров показано · {} заменено более свежими",
            result.renderer, result.presented, result.superseded
        );
        if parent_channel.is_none() {
            let bitrate = SessionBitrate {
                requested_kbps: requested_bitrate_kbps,
                initial_kbps: mode.bitrate_kbps,
                server_recommended,
            };
            match write_session_telemetry(&result, adaptation.as_ref(), bitrate) {
                Ok(path) => println!("Диагностика сеанса · {}", path.display()),
                Err(error) => eprintln!("Не удалось сохранить диагностику Beam: {error}"),
            }
        }
        if result.preview_frames > 0 {
            println!("BeamPiP · {} кадров загружено", result.preview_frames);
        }
        if let Some(first) = result.first_presented {
            println!(
                "До первого вывода видео {} мс",
                (before_native + first).as_millis()
            );
        }
        if let Some(audio) = result.audio {
            let device_channels = audio
                .device_channels
                .map_or_else(|| "н/д".into(), |channels| channels.to_string());
            println!(
                "Звук · каналов в потоке {} · каналов устройства {device_channels}",
                audio.stream_channels
            );
            println!(
                "Звук · {} блоков передано на устройство · {} пропущено в очереди · {} ошибок",
                audio.queued, audio.overrun, audio.errors
            );
            println!(
                "Звук · очередь до {} мс · {} блоков с компенсацией потерь Opus",
                audio.peak_queue_ms, audio.concealed
            );
            let device_buffer = audio
                .device_buffer_ms
                .map_or_else(|| "н/д".into(), |ms| format!("{ms} мс"));
            println!(
                "Звук · буфер устройства {device_buffer} · пауза между блоками до {} мс · {} пропусков при получении блоков подряд",
                audio.max_packet_gap_ms, audio.burst_overruns
            );
            println!(
                "Звук · интервал приёма UDP до {} мс · ожидание Opus до {} мс · {} пакетов отброшено до декодирования",
                audio.udp_gap_ms, audio.decode_wait_ms, audio.pending_discarded
            );
        }
        if let Some(stats) = result.metrics {
            print_metrics(stats, start);
        }
        if let Some(error) = result.ended_with_error {
            #[cfg(windows)]
            record_failure("active_viewer", &error);
            return Err(error.into());
        }
        return Ok(());
    }
    #[cfg(not(feature = "viewer"))]
    let _ = profile_name;
    let stats = decoder.run(request, Duration::from_secs(seconds.unwrap_or(10)))?;
    print_metrics(stats, start);
    Ok(())
}

fn check_session_availability(
    active: Option<u32>,
    interactive: bool,
    independent_display: bool,
    auxiliary: bool,
) -> Result<()> {
    if auxiliary {
        return if independent_display && active.is_some_and(|count| count > 0) {
            Ok(())
        } else {
            Err(invalid("Основной независимый сеанс больше недоступен").into())
        };
    }
    if active == Some(0) || (interactive && independent_display) {
        return Ok(());
    }
    let message = if interactive {
        "Сервер занят. Для отдельного сеанса нужен физический экран и поддержка независимых потоков."
    } else {
        "Для видеопробы нужен сервер без активных сеансов."
    };
    Err(Error::other(message).into())
}

fn valid_channel(value: &str) -> bool {
    value.len() == 32 && value.bytes().all(|byte| byte.is_ascii_hexdigit())
}

pub(crate) fn supported_mode(mode: &VideoMode) -> bool {
    beam_client_core::profiles::supported_mode(mode.width, mode.height, mode.fps, mode.bitrate_kbps)
}

#[cfg(all(windows, feature = "viewer"))]
struct SessionBitrate {
    requested_kbps: i32,
    initial_kbps: i32,
    server_recommended: bool,
}

#[cfg(all(windows, feature = "viewer"))]
fn write_session_telemetry(
    result: &beam_media::viewer::Presentation,
    adaptation: Option<&crate::session::network::Report>,
    bitrate: SessionBitrate,
) -> std::io::Result<std::path::PathBuf> {
    use serde_json::json;
    let latency = |value: Option<beam_media::viewer::Percentile>| {
        value.map(|item| {
            json!({
                "p95_ms": item.ms,
                "samples": item.samples,
                "capped": item.capped,
            })
        })
    };
    let metrics = result.metrics.map(|metrics| {
        let seconds = metrics.receive_time.as_secs_f64();
        json!({
            "codec": metrics.codec.name(),
            "resolution": [metrics.size.0, metrics.size.1],
            "seconds": (seconds > 0.0).then_some(seconds),
            "average_presented_fps": (seconds > 0.0).then(|| result.presented as f64 / seconds),
            "average_payload_mbps": (seconds > 0.0).then(|| metrics.bytes as f64 * 8.0 / seconds / 1e6),
            "received_frames": metrics.received,
            "decoded_frames": metrics.decoded,
            "video_sequence_gaps": metrics.gaps,
            "decode_errors": metrics.decode_errors,
            "last_decoder_error": metrics.last_decode_error,
            "recovered_video_packets": metrics.video_recovered,
            "stale_decoder_frames": metrics.video_queue.stale_frames,
            "peak_decode_queue_frames": metrics.video_queue.peak_frames,
            "decode_queue_flushes": metrics.video_queue.queue_flushes,
            "hardware_frames": metrics.hardware_frames,
            "bytes": metrics.bytes,
        })
    });
    let telemetry = result.telemetry;
    let packets = beam_media::network_observation();
    let percent = |part: u64, whole: u64| (whole != 0).then(|| part as f64 * 100.0 / whole as f64);
    let applied =
        adaptation.and_then(|report| (report.encoder_kbps > 0).then_some(report.encoder_kbps));
    let received = result.metrics.and_then(|metrics| {
        let seconds = metrics.receive_time.as_secs_f64();
        (seconds > 0.0 && metrics.bytes > 0)
            .then(|| (metrics.bytes as f64 * 8.0 / seconds / 1000.0).round() as u32)
    });
    let geometry = result.geometry;
    let report = json!({
        "schema": 2,
        "client_version": env!("CARGO_PKG_VERSION"),
        "renderer": result.renderer,
        "overlay_gpu_updates": result.overlay_gpu_updates,
        "stream_width": result.metrics.map(|metrics| metrics.size.0),
        "stream_height": result.metrics.map(|metrics| metrics.size.1),
        "swapchain_width": geometry.swapchain_width,
        "swapchain_height": geometry.swapchain_height,
        "window_client_width": geometry.client_width,
        "window_client_height": geometry.client_height,
        "viewport_width": geometry.viewport_width,
        "viewport_height": geometry.viewport_height,
        "presentation_width": geometry.presentation_width,
        "presentation_height": geometry.presentation_height,
        "window_dpi_scale": geometry.dpi_scale,
        "requested_bitrate_kbps": bitrate.requested_kbps,
        "initial_bitrate_kbps": bitrate.initial_kbps,
        "effective_bitrate_kbps": applied.or(received),
        "effective_bitrate_basis": applied.map(|_| "host_encoder").or(received.map(|_| "received_payload")),
        "bitrate_source": if bitrate.server_recommended { "server_recommended" } else { "manual" },
        "graphics_hresult": result.graphics_hresult,
        "recovery": {
            "link_interruptions": result.recovery.link_interruptions,
            "graphics_interruptions": result.recovery.graphics_interruptions,
            "recovered_in_place": result.recovery.recovered_in_place,
            "longest_recovery_ms": result.recovery.longest_recovery_ms,
            "viewer_idr_requests": result.recovery.viewer_idr_requests,
            "deadline_exceeded": result.recovery.expired,
        },
        "failure": result.ended_with_error.as_ref().map(ToString::to_string),
        "interrupted": result.ended_with_error.is_some(),
        "input_queue": {
            "peak_pending": result.input_queue.peak_pending,
            "merged_events": result.input_queue.merged_events,
            "discarded_motion": result.input_queue.discarded_motion,
            "reliable_overflows": result.input_queue.reliable_overflows,
        },
        "first_present_after_native_start_ms": result.first_presented.map(|time| time.as_secs_f64() * 1000.0),
        "presented_frames": result.presented,
        "superseded_before_present": result.superseded,
        "adaptation": adaptation,
        "video_packets": {
            "expected_in_observed_blocks": packets.packets_expected,
            "missing_before_fec": packets.packets_missing,
            "recovered": packets.packets_recovered,
            "observed_loss_percent": percent(packets.packets_missing, packets.packets_expected),
            "recovered_percent_of_missing": percent(packets.packets_recovered, packets.packets_missing),
            "remaining_missing_after_fec": packets.packets_missing.saturating_sub(packets.packets_recovered),
            "video_jitter_us": packets.video_jitter_us,
            "max_reorder_wait_ms": packets.max_reorder_wait_ms,
        },
        "latency": {
            "decoder_call": latency(telemetry.decode_p95),
            "network_rtt": latency(telemetry.rtt_p95),
            "client_input_queue": latency(result.input_queue_p95),
            "client_input_to_transport": latency(result.input_to_transport_p95),
            "host_capture_and_encode": latency(telemetry.host_processing_p95),
            "video_assembly": latency(telemetry.video_assembly_p95),
            "assembly_to_decode_submission": latency(telemetry.decode_submission_p95),
            "decode_to_present": latency(telemetry.decode_to_present_p95),
            "first_packet_to_present": latency(telemetry.packet_to_present_p95),
            "estimated_capture_to_present": latency(telemetry.estimated_e2e_p95),
        },
        "process": {
            "average_cpu_percent_all_logical_cores": telemetry.usage.cpu_percent,
            "working_set_bytes": telemetry.usage.working_set_bytes,
            "peak_working_set_bytes": telemetry.usage.peak_working_set_bytes,
        },
        "video": metrics,
    });
    crate::diagnostics::write("session", &report)
}

fn print_metrics(stats: Metrics, start: Instant) {
    let time = stats.receive_time.as_secs_f64();
    println!(
        "До первого декодированного кадра {} мс (медиатранспорт {} мс)",
        (stats.native_started.duration_since(start) + stats.first_frame).as_millis(),
        stats.first_frame.as_millis()
    );
    println!("Запуск медиатранспорта {} мс", stats.startup.as_millis());
    let stages = stats
        .startup_timings
        .stages()
        .map(|(name, elapsed)| format!("{name} {} мс", elapsed.as_millis()))
        .collect::<Vec<_>>()
        .join(" · ");
    println!("Этапы подключения · {stages}");
    let crypto = stats.receive_crypto;
    if crypto.video.opened != 0 || crypto.video.rejected != 0 {
        println!(
            "Видео AES-GCM · {} пакетов расшифровано · {} отклонено",
            crypto.video.opened, crypto.video.rejected
        );
    }
    if crypto.audio.opened != 0 || crypto.audio.rejected != 0 {
        println!(
            "Звук AES-CBC · {} пакетов расшифровано · {} отклонено",
            crypto.audio.opened, crypto.audio.rejected
        );
    }
    if stats.video_recovered != 0 {
        println!(
            "Видео RTP · {} пакетов восстановлено FEC",
            stats.video_recovered
        );
    }
    if stats.audio_recovered != 0 {
        println!(
            "Звук RTP · {} пакетов восстановлено FEC",
            stats.audio_recovered
        );
    }
    println!(
        "Кадры {} {}×{} · {:.2} FPS · {} принято · {} декодировано",
        stats.codec.name(),
        stats.size.0,
        stats.size.1,
        stats.decoded as f64 / time,
        stats.received,
        stats.decoded
    );
    println!(
        "Разрывы последовательности кадров {} · ошибки декодирования {}",
        stats.gaps, stats.decode_errors
    );
    println!(
        "Очередь декодера · до {} кадров · {} переполнений · {} некорректных кадров",
        stats.video_queue.peak_frames,
        stats.video_queue.queue_flushes,
        stats.video_queue.invalid_frames,
    );
    println!(
        "Декодер · D3D11VA {} кадров · программно {} · переходов {}",
        stats.hardware_frames,
        stats.decoded.saturating_sub(stats.hardware_frames),
        stats.decoder_fallbacks,
    );
    println!(
        "Видеоданные {:.2} Мбит/с · декодирование в среднем {:.2} мс на принятый кадр",
        stats.bytes as f64 * 8.0 / time / 1_000_000.0,
        stats.decode_us as f64 / stats.received as f64 / 1_000.0
    );
    if stats.host_time_samples > 0 {
        println!(
            "Обработка кадра сервером {:.2} мс",
            stats.host_time_us as f64 / stats.host_time_samples as f64 / 1000.0
        );
    }
    println!(
        "Сборка кадра из пакетов {:.2} мс",
        stats.assembly_time_us as f64 / stats.received as f64 / 1000.0
    );
    if let Some((rtt, variance)) = stats.rtt {
        println!("RTT канала управления {rtt} мс · разброс {variance} мс");
    } else {
        println!("Свежего замера RTT канала управления нет");
    }
}

fn invalid(message: &str) -> Error {
    Error::new(ErrorKind::InvalidInput, message)
}

fn hex(bytes: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut text = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        text.push(char::from(HEX[usize::from(byte >> 4)]));
        text.push(char::from(HEX[usize::from(byte & 15)]));
    }
    text
}


#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn weak_link_hint_does_not_replace_the_budget_for_a_faster_or_larger_stream() {
        let requested = parse_profile("1920x1080x120x18000").unwrap();
        let weak = parse_profile("1280x720x30x4000").unwrap();
        let matching = parse_profile("1920x1080x120x16000").unwrap();
        assert_eq!(
            matching_session_recommendation(requested, weak, false),
            None
        );
        assert_eq!(
            matching_session_recommendation(requested, matching, true),
            None
        );
        assert_eq!(
            matching_session_recommendation(requested, matching, false),
            Some(16000)
        );
        let excessive = parse_profile("1920x1080x120x24000").unwrap();
        assert_eq!(
            matching_session_recommendation(requested, excessive, false),
            None
        );
    }

    #[test]
    fn retries_network_loss_without_restarting_protected_or_intentionally_closed_sessions() {
        assert_eq!(
            classify(&Error::other(beam_media::SessionEnd(10054))),
            Failure::TransientLink
        );
        assert_eq!(
            classify(&Error::other(beam_media::SessionEnd(-105))),
            Failure::TransientLink
        );
        assert_eq!(
            classify(&Error::other(beam_media::SessionEnd(-103))),
            Failure::Final
        );
        assert_eq!(
            classify(&Error::other(beam_media::SessionEnd(0))),
            Failure::Final
        );
        assert_eq!(
            classify(&Error::new(
                ErrorKind::TimedOut,
                beam_media::MissingFirstVideoFrame
            )),
            Failure::FirstFrame
        );
    }

    #[test]
    fn server_profiles_are_optional_bounded_and_route_aware() {
        let mut info = ServerInfo::paired_response("Host".into(), "test".into(), 47984).unwrap();
        let local = "::ffff:192.168.1.12".parse().unwrap();
        let tunnel = "100.72.4.3".parse().unwrap();
        let fast_response = Duration::from_millis(5);
        assert!(
            StreamProfile::Auto
                .recommend(&info, local, fast_response)
                .is_none()
        );
        info.balanced_profile = Some("1920x1080x60x20000".into());
        info.weak_link_profile = Some("1280x720x30x4000".into());
        info.weak_link_start_kbps = Some("1500".into());
        let balanced = StreamProfile::Auto
            .recommend(&info, local, fast_response)
            .unwrap();
        assert_eq!(
            (
                balanced.mode.width,
                balanced.mode.fps,
                balanced.mode.bitrate_kbps
            ),
            (1920, 60, 20000)
        );
        assert_eq!(balanced.start_kbps, None);
        for (profile, peer, response_time) in [
            (StreamProfile::WeakLink, local, fast_response),
            (StreamProfile::Auto, tunnel, fast_response),
            (StreamProfile::Auto, local, SLOW_LOCAL_RESPONSE),
        ] {
            let weak = profile.recommend(&info, peer, response_time).unwrap();
            assert_eq!(
                (weak.mode.width, weak.mode.fps, weak.mode.bitrate_kbps),
                (1280, 30, 4000)
            );
            assert_eq!(weak.start_kbps, Some(1500));
        }
        assert!(
            StreamProfile::Manual
                .recommend(&info, local, SLOW_LOCAL_RESPONSE)
                .is_none()
        );
        for start in [None, Some("bad"), Some("999"), Some("1501"), Some("4000")] {
            info.weak_link_start_kbps = start.map(str::to_owned);
            let weak = StreamProfile::WeakLink
                .recommend(&info, local, fast_response)
                .unwrap();
            assert_eq!(weak.start_kbps, None);
            assert_eq!(weak.mode.bitrate_kbps, 4000);
        }
        for malformed in [
            "nope",
            "1921x1080x60x4000",
            "1280x720x121x9000",
            "640x360x24x999",
            "640x360x24x1000x0",
        ] {
            info.balanced_profile = Some(malformed.into());
            let result = StreamProfile::Auto
                .recommend(&info, local, fast_response)
                .unwrap();
            assert_eq!(result.name, "Слабый канал");
        }
        info.balanced_profile = Some("960x540x30x3000".into());
        info.weak_link_profile = Some("960x540x30x3000".into());
        info.weak_link_start_kbps = Some("1200".into());
        let limited = StreamProfile::Auto
            .recommend(&info, local, fast_response)
            .unwrap();
        assert_eq!(limited.name, "Сбалансированный");
        assert_eq!(limited.mode.bitrate_kbps, 3000);
        assert_eq!(limited.start_kbps, Some(1200));
        info.weak_link_profile = Some("960x540x24x3000".into());
        assert_eq!(
            StreamProfile::Auto
                .recommend(&info, local, fast_response)
                .unwrap()
                .start_kbps,
            None
        );
        info.balanced_profile = Some("invalid".into());
        info.weak_link_profile = Some("invalid".into());
        assert!(
            StreamProfile::Auto
                .recommend(&info, local, fast_response)
                .is_none()
        );
    }

    #[test]
    fn busy_hosts_allow_only_independent_interactive_streams() {
        assert!(check_session_availability(Some(1), true, true, false).is_ok());
        assert!(check_session_availability(Some(1), true, true, true).is_ok());
        assert!(check_session_availability(Some(1), false, true, false).is_err());
        assert!(check_session_availability(Some(1), true, false, false).is_err());
        assert!(check_session_availability(Some(0), true, true, true).is_err());
        assert!(check_session_availability(Some(0), true, false, false).is_ok());
    }

    #[test]
    fn rtsp_uses_the_authenticated_peer_and_rejects_plaintext() {
        let peer = "[fe80::42%7]:48995".parse().unwrap();
        let (addr, rtsp) = verified_rtsp_endpoint("rtspenc://192.168.0.1:49021", peer).unwrap();
        assert_eq!(addr.to_str().unwrap(), "fe80::42%7");
        assert_eq!(rtsp.to_str().unwrap(), "rtspenc://[fe80::42%7]:49021");
        for url in [
            "rtsp://host:49021",
            "rtspenc://host",
            "rtspenc://host:0",
            "rtspenc://host:65536",
            "rtspenc://user@host:49021",
            "rtspenc://host:49021/?x=1",
        ] {
            assert!(verified_rtsp_endpoint(url, peer).is_err(), "{url}");
        }
    }
}
