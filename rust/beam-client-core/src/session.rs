//! The encoded-packet handoff between a platform transport and its decoder.
use beam_protocol::Result;
use hyper::Uri;
use std::{
    ffi::CString,
    io::{self, Error, ErrorKind},
    net::SocketAddr,
    time::{Duration, Instant},
};

pub use beam_netcore::{audio_fec, encoder_kbps, latency, video_fec};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Track {
    Video,
    Audio,
}

pub struct EncodedPacket<'a> {
    pub track: Track,
    pub bytes: &'a [u8],
    pub pts_us: i64,
    pub key_frame: bool,
}

pub trait PacketSink: Send + Sync {
    fn submit(&self, packet: EncodedPacket<'_>) -> io::Result<()>;
}

pub struct SessionRequest {
    pub app_id: i32,
    pub options: crate::profiles::StreamOptions,
}

/// The platform transport owns the active network session and stops it on drop.
pub trait ActiveSession: Send {
    fn stop(&mut self);
}

pub trait EncodedTransport: Send + Sync {
    fn start(
        &self,
        host: crate::net::VerifiedHost,
        request: SessionRequest,
        sink: Box<dyn PacketSink>,
    ) -> beam_protocol::Result<Box<dyn ActiveSession>>;
}

fn invalid(message: &str) -> Error {
    Error::new(ErrorKind::InvalidInput, message)
}

pub fn game_stream_version(version: Option<&str>) -> Result<CString> {
    let version = version.ok_or_else(|| invalid("Отсутствует версия протокола GameStream"))?;
    let mut parts = version.split('.');
    if !(0..4).all(|_| parts.next().is_some_and(|part| part.parse::<i32>().is_ok()))
        || parts.next().is_some()
    {
        return Err(invalid("Некорректная версия протокола GameStream").into());
    }
    Ok(CString::new(version)?)
}

pub fn verified_rtsp_endpoint(url: &str, mut peer: SocketAddr) -> Result<(CString, CString)> {
    let uri: Uri = url
        .parse()
        .map_err(|_| invalid("Неверный адрес медиасеанса Beam"))?;
    let port = uri.port_u16().filter(|&port| port != 0);
    if uri.scheme_str() != Some("rtspenc")
        || uri.path() != "/"
        || uri.query().is_some()
        || uri.authority().is_some_and(|a| a.as_str().contains('@'))
    {
        return Err(invalid("Ожидался защищённый адрес медиасеанса Beam").into());
    }
    peer.set_port(port.ok_or_else(|| invalid("Отсутствует порт медиасеанса Beam"))?);
    // A private address returned by the host may be unreachable through a port forward.
    // Reuse the actual TLS peer, including the interface scope for a link-local IPv6 address.
    let address = match peer {
        SocketAddr::V6(ip) if ip.scope_id() != 0 => format!("{}%{}", ip.ip(), ip.scope_id()),
        _ => peer.ip().to_string(),
    };
    Ok((
        CString::new(address)?,
        CString::new(format!("rtspenc://{peer}"))?,
    ))
}

/// Tracks Android video silence independently of incoming audio and control packets.
#[derive(Default)]
pub struct VideoRecovery {
    last_video: Option<Instant>,
    last_request: Option<Instant>,
    waiting: bool,
    playing: bool,
    restorations: u32,
}

impl VideoRecovery {
    pub fn format(&mut self, now: Instant) {
        self.last_video = Some(now);
        self.last_request = None;
        self.playing = false;
    }

    /// Returns whether to report a stall and whether to request a key frame.
    pub fn poll(&mut self, now: Instant) -> (bool, bool) {
        let silent = self
            .last_video
            .is_some_and(|last| now.saturating_duration_since(last) >= Duration::from_millis(850));
        if !self.waiting && !silent {
            return (false, false);
        }
        let announce = !self.waiting;
        self.waiting = true;
        let request = self
            .last_request
            .is_none_or(|last| now.saturating_duration_since(last) >= Duration::from_secs(1));
        if request {
            self.last_request = Some(now);
        }
        (announce, request)
    }

    pub fn reconnect(&mut self) {
        self.waiting = true;
        self.last_video = None;
    }

    /// A playable key frame is required to exit recovery.
    pub fn accepted(&mut self, now: Instant, key: bool) -> bool {
        self.last_video = Some(now);
        if !key {
            return false;
        }
        let notify = !self.playing || self.waiting;
        self.restorations += u32::from(self.waiting);
        self.waiting = false;
        self.playing = true;
        self.last_request = None;
        notify
    }

    pub fn restorations(&self) -> u32 {
        self.restorations
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rtsp_uses_verified_tls_peer_and_preserves_encryption() {
        let peer = "192.0.2.42:47984".parse().unwrap();
        let (address, endpoint) =
            verified_rtsp_endpoint("rtspenc://192.168.1.5:48010/", peer).unwrap();
        assert_eq!(address.to_str().unwrap(), "192.0.2.42");
        assert_eq!(endpoint.to_str().unwrap(), "rtspenc://192.0.2.42:48010");
        assert!(verified_rtsp_endpoint("rtsp://192.168.1.5:48010/", peer).is_err());
    }

    #[test]
    fn video_stall_requests_idr_until_a_key_frame_or_reconnect() {
        let start = Instant::now();
        let now = |ms| start + Duration::from_millis(ms);
        let mut video = VideoRecovery::default();
        video.format(start);
        assert!(video.accepted(now(20), true));
        assert_eq!(video.poll(now(800)), (false, false));
        assert_eq!(video.poll(now(870)), (true, true));
        assert!(!video.accepted(now(900), false));
        assert_eq!(video.poll(now(1000)), (false, false));
        assert_eq!(video.poll(now(1870)), (false, true));
        assert!(video.accepted(now(1880), true));
        assert_eq!(video.poll(now(1900)), (false, false));
        assert_eq!(video.restorations(), 1);
        video.reconnect();
        video.format(now(2000));
        assert!(video.accepted(now(2050), true));
        assert_eq!(video.restorations(), 2);
    }

    #[test]
    fn missing_initial_idr_also_enters_recovery() {
        let now = Instant::now();
        let mut video = VideoRecovery::default();
        video.format(now);
        assert_eq!(video.poll(now + Duration::from_millis(850)), (true, true));
    }
}
