#![cfg(any(feature = "windows-probe", all(target_os = "android", feature = "android-transport")))]

use std::{
    ffi::{CStr, c_char, c_void},
    io::{Error, ErrorKind, Result},
    net::IpAddr,
    ptr::{self, NonNull},
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc::{self, RecvTimeoutError},
    },
    thread,
    time::{Duration, Instant},
};

#[cfg(feature = "windows-viewer")]
mod audio;
mod audio_reorder;
mod audio_stream;
mod control_cipher;
mod control_feedback;
mod control_receive;
mod control_recovery;
mod control_send;
mod control_tcp;
#[path = "../../wire/control_v2.rs"]
mod control_v2;
#[path = "../../../common/rust-network/src/frame_observer.rs"]
mod frame_observer;
mod input_send;
#[cfg(windows)]
mod low_latency;
mod socket;
#[cfg(target_os = "android")]
pub mod android;
mod media_ping;
mod media_receive;
mod network_observation;
pub use network_observation::{NetworkObservation, network_observation};
mod packet_crypto;
pub use packet_crypto::{MediaCryptoStats, PacketCryptoStats};
#[cfg(feature = "windows-viewer")]
pub mod pairing;
mod rtsp_exchange;
mod rtsp_session;
mod rtsp_tcp;
mod sdp;
mod transport;
pub use transport::StartupTimings;
mod video_packet;
pub use video_packet::QueueStats as VideoQueueStats;
mod video_payload;
mod video_reorder;
mod video_stream;
#[cfg(feature = "windows-viewer")]
pub mod viewer;

static IN_USE: AtomicBool = AtomicBool::new(false);

pub use beam_client_core::quality::VideoMode;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(i32)]
pub enum VideoCodec {
    #[default]
    H264 = 0x0001,
    Hevc = 0x0100,
    Av1 = 0x1000,
}

impl VideoCodec {
    pub const fn name(self) -> &'static str {
        match self {
            Self::H264 => "H.264",
            Self::Hevc => "HEVC",
            Self::Av1 => "AV1",
        }
    }

    pub const fn argument(self) -> &'static str {
        match self {
            Self::H264 => "h264",
            Self::Hevc => "hevc",
            Self::Av1 => "av1",
        }
    }

    fn from_format(format: i32) -> Option<Self> {
        match format {
            0x0001 => Some(Self::H264),
            0x0100 => Some(Self::Hevc),
            0x1000 => Some(Self::Av1),
            _ => None,
        }
    }

    fn allowed_formats(self, host: i32, available: i32) -> i32 {
        // ServerCodecModeSupport and VIDEO_FORMAT use different bits for AV1.
        const SERVER_AV1_MAIN8: i32 = 0x0001_0000;
        let mut formats = host & (Self::H264 as i32 | Self::Hevc as i32);
        if host & SERVER_AV1_MAIN8 != 0 {
            formats |= Self::Av1 as i32;
        }
        let fallback = Self::H264 as i32
            | if self == Self::Av1 {
                Self::Hevc as i32
            } else {
                0
            };
        (fallback | self as i32) & formats & available
    }
}

pub struct Host<'a> {
    pub address: &'a CStr,
    pub peer: IpAddr,
    pub app_version: &'a CStr,
    pub rtsp_url: &'a CStr,
    pub codec_modes: i32,
}

pub struct StreamRequest<'a> {
    pub host: Host<'a>,
    pub mode: VideoMode,
    pub key: &'a [u8; 16],
    pub iv: &'a [u8; 16],
    pub client_audio: bool,
    pub start_muted: bool,
    pub audio_layout: AudioLayout,
    pub desktop_control: bool,
    pub start_control: bool,
    pub gamepad: bool,
    pub retry_on_startup_loss: bool,
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
#[repr(i32)]
pub enum AudioLayout {
    #[default]
    Stereo = 2,
    Surround51 = 6,
    Surround71 = 8,
}

impl AudioLayout {
    pub const ALL: [Self; 3] = [Self::Stereo, Self::Surround51, Self::Surround71];

    pub const fn from_channels(channels: i32) -> Option<Self> {
        match channels {
            2 => Some(Self::Stereo),
            6 => Some(Self::Surround51),
            8 => Some(Self::Surround71),
            _ => None,
        }
    }

    pub const fn channels(self) -> i32 {
        self as i32
    }

    pub const fn speaker_mask(self) -> i32 {
        match self {
            Self::Stereo => 0x03,
            Self::Surround51 => 0x3f,
            Self::Surround71 => 0x63f,
        }
    }

    pub const fn launch_info(self) -> i32 {
        (self.speaker_mask() << 16) | self.channels()
    }

    const fn stream_config(self) -> i32 {
        (self.speaker_mask() << 16) | (self.channels() << 8) | 0xca
    }

    pub const fn argument(self) -> &'static str {
        match self {
            Self::Stereo => "stereo",
            Self::Surround51 => "5.1",
            Self::Surround71 => "7.1",
        }
    }
}

#[repr(C)]
struct Connection {
    address: *const c_char,
    app_version: *const c_char,
    rtsp_url: *const c_char,
    codec_modes: i32,
    width: i32,
    height: i32,
    fps: i32,
    bitrate: i32,
    packet_size: i32,
    network_mode: i32,
    client_audio: i32,
    audio_configuration: i32,
    desktop_control: i32,
    gamepad: i32,
    key: *const u8,
    iv: *const u8,
    retry_on_startup_loss: bool,
}

fn network_parameters(peer: IpAddr) -> (i32, i32) {
    const REMOTE: i32 = 1;
    const AUTO: i32 = 2;
    // Loopback cannot use NAT64. Preserve the previous remote IPv6 packet
    // cap and QoS behaviour without waiting for a DNS64 discovery query.
    if peer == IpAddr::V6(std::net::Ipv6Addr::LOCALHOST) {
        (1184, REMOTE)
    } else {
        (1392, AUTO)
    }
}

unsafe extern "C" { fn beam_launch_extension() -> *const c_char; }

pub fn launch_extension() -> &'static str {
    // The transport returns a static ASCII protocol suffix.
    unsafe { CStr::from_ptr(beam_launch_extension()) }
        .to_str()
        .expect("Moonlight launch protocol suffix")
}
#[cfg(feature = "windows-probe")]
include!("windows_decoder.rs");

#[derive(Debug)]
pub struct MissingFirstVideoFrame;

impl std::fmt::Display for MissingFirstVideoFrame {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str("РџРµСЂРІС‹Р№ РєР»СЋС‡РµРІРѕР№ РєР°РґСЂ РЅРµ РїРѕР»СѓС‡РµРЅ (в€’101)")
    }
}

impl std::error::Error for MissingFirstVideoFrame {}

#[derive(Debug)]
pub struct SessionStartup {
    pub stage: i32,
    pub code: i32,
    timing: String,
}

impl std::fmt::Display for SessionStartup {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            out,
            "РќРµ СѓРґР°Р»РѕСЃСЊ Р·Р°РїСѓСЃС‚РёС‚СЊ РјРµРґРёР°СЃРµР°РЅСЃ Beam. Р­С‚Р°Рї {}, РєРѕРґ {}",
            self.stage, self.code
        )?;
        if !self.timing.is_empty() {
            write!(out, " ({})", self.timing)?;
        }
        Ok(())
    }
}

impl std::error::Error for SessionStartup {}

#[derive(Debug)]
pub struct SessionEnd(pub i32);

pub(crate) const VIDEO_STALLED: i32 = -106;
pub(crate) const INPUT_STALLED: i32 = -107;
pub(crate) const INPUT_QUEUE_OVERFLOW: i32 = -108;
const DECODE_NO_FRAME: i32 = -109;

impl SessionEnd {
    pub fn retryable(&self) -> bool {
        matches!(
            self.0,
            -100 | -102 | -105 | VIDEO_STALLED | INPUT_STALLED | INPUT_QUEUE_OVERFLOW | 10050
                ..=10054 | 10060 | 10064 | 10065
        )
    }
}

impl std::fmt::Display for SessionEnd {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let reason = match self.0 {
            -100 => "РќРµ РїРѕСЃС‚СѓРїР°РµС‚ РІРёРґРµРѕ РѕС‚ СЃРµСЂРІРµСЂР°",
            VIDEO_STALLED => "РќРµ СѓРґР°Р»РѕСЃСЊ РІРѕСЃСЃС‚Р°РЅРѕРІРёС‚СЊ РІРёРґРµРѕРїРѕС‚РѕРє",
            INPUT_STALLED => {
                "РљР°РЅР°Р» СѓРїСЂР°РІР»РµРЅРёСЏ РїРµСЂРµСЃС‚Р°Р» РїРѕРґС‚РІРµСЂР¶РґР°С‚СЊ РІРІРѕРґ"
            }
            INPUT_QUEUE_OVERFLOW => "РџРµСЂРµРїРѕР»РЅРёР»Р°СЃСЊ РѕС‡РµСЂРµРґСЊ РІРІРѕРґР°",
            -103 => {
                "РЎРµСЂРІРµСЂ РѕСЃС‚Р°РЅРѕРІРёР» РїРѕРєР°Р· Р·Р°С‰РёС‰С‘РЅРЅРѕРіРѕ СЃРѕРґРµСЂР¶РёРјРѕРіРѕ"
            }
            -104 => "РЎРµСЂРІРµСЂ РЅРµ СЃРјРѕРі РѕР±СЂР°Р±РѕС‚Р°С‚СЊ РІРёРґРµРѕРєР°РґСЂ",
            code if SessionEnd(code).retryable() => {
                "РџСЂРµСЂРІР°Р»Р°СЃСЊ СЃРІСЏР·СЊ СЃ СЃРµСЂРІРµСЂРѕРј"
            }
            _ => "РњРµРґРёР°СЃРµР°РЅСЃ Р·Р°РІРµСЂС€РёР»СЃСЏ СЃ РѕС€РёР±РєРѕР№",
        };
        write!(out, "{reason} ({})", self.0)
    }
}

impl std::error::Error for SessionEnd {}

fn connection_ended(code: i32) -> Error {
    if code == video_stream::NO_FRAME && !transport::cancelled() {
        Error::new(ErrorKind::TimedOut, MissingFirstVideoFrame)
    } else {
        Error::other(SessionEnd(code))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hevc_preference_keeps_compatible_h264_fallback() {
        let h264 = VideoCodec::H264 as i32;
        let hevc = VideoCodec::Hevc as i32;
        assert_eq!(
            VideoCodec::H264.allowed_formats(h264 | hevc, h264 | hevc),
            h264
        );
        assert_eq!(
            VideoCodec::Hevc.allowed_formats(h264 | hevc, h264 | hevc),
            h264 | hevc
        );
        assert_eq!(VideoCodec::Hevc.allowed_formats(h264, h264 | hevc), h264);
        assert_eq!(VideoCodec::Hevc.allowed_formats(h264 | hevc, h264), h264);
        assert_eq!(VideoCodec::Hevc.allowed_formats(hevc, h264), 0);
        let av1 = VideoCodec::Av1 as i32;
        assert_eq!(
            VideoCodec::Av1.allowed_formats(0x1_0000 | h264 | hevc, av1 | h264 | hevc),
            av1 | h264 | hevc
        );
        assert_eq!(
            VideoCodec::Av1.allowed_formats(h264 | hevc, av1 | h264 | hevc),
            h264 | hevc
        );
        assert_eq!(VideoCodec::Av1.allowed_formats(0x1_0000 | h264, h264), h264);
    }
}

fn with_watchdog<T>(
    duration: Duration,
    wake: impl FnOnce() + Send,
    operation: impl FnOnce() -> T,
) -> Result<T> {
    thread::scope(|scope| {
        let (cancel, wait) = mpsc::sync_channel::<()>(0);
        let watchdog = thread::Builder::new().spawn_scoped(scope, move || {
            if matches!(wait.recv_timeout(duration), Err(RecvTimeoutError::Timeout)) {
                wake()
            }
        })?;
        let result = operation();
        drop(cancel);
        let _ = watchdog.join();
        Ok(result)
    })
}
