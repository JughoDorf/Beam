use std::{net::IpAddr, time::Duration};

use beam_protocol::ServerInfo;
use serde::{Deserialize, Serialize};

pub const SLOW_LOCAL_RESPONSE: Duration = Duration::from_millis(50);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct VideoMode {
    pub width: i32,
    pub height: i32,
    pub fps: i32,
    pub bitrate_kbps: i32,
}

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum StreamProfile {
    Auto,
    WeakLink,
    Manual,
}

pub struct Recommendation {
    pub name: &'static str,
    pub mode: VideoMode,
    pub start_kbps: Option<i32>,
}

impl StreamProfile {
    pub fn recommend(
        self,
        info: &ServerInfo,
        peer: IpAddr,
        response_time: Duration,
    ) -> Option<Recommendation> {
        if self == Self::Manual {
            return None;
        }
        let weak = info
            .weak_link_profile
            .as_deref()
            .and_then(parse_profile)
            .map(|mode| Recommendation {
                name: "Слабый канал",
                mode,
                start_kbps: info
                    .weak_link_start_kbps
                    .as_deref()
                    .and_then(|value| value.parse::<i32>().ok())
                    .filter(|&start| {
                        (1_000..=1_500).contains(&start)
                            && (start + 1..=4_000).contains(&mode.bitrate_kbps)
                    }),
            });
        // A private address can also sit behind a VPN or a routed link. Use
        // the existing protected request as a latency signal, never as a rate estimate.
        if self == Self::Auto
            && is_local(peer)
            && response_time < SLOW_LOCAL_RESPONSE
            && let Some(mode) = info.balanced_profile.as_deref().and_then(parse_profile)
        {
            return Some(Recommendation {
                name: "Сбалансированный",
                mode,
                // A server-side bandwidth limit can collapse both profiles
                // into the same mode. Keep its gentle start on a fast LAN too.
                start_kbps: weak
                    .filter(|weak| weak.mode == mode)
                    .and_then(|weak| weak.start_kbps),
            });
        }
        weak
    }
}

pub fn parse_profile(value: &str) -> Option<VideoMode> {
    let mut fields = value.split('x');
    let mode = VideoMode {
        width: fields.next()?.parse().ok()?,
        height: fields.next()?.parse().ok()?,
        fps: fields.next()?.parse().ok()?,
        bitrate_kbps: fields.next()?.parse().ok()?,
    };
    (fields.next().is_none()
        && crate::profiles::supported_mode(mode.width, mode.height, mode.fps, mode.bitrate_kbps))
    .then_some(mode)
}

pub fn matching_session_recommendation(
    requested: VideoMode,
    recommendation: VideoMode,
    manual_bitrate: bool,
) -> Option<i32> {
    // The advertised budget describes a specific mode. A budget for a smaller
    // or slower stream is not a suitable starting point for the chosen mode.
    (!manual_bitrate
        && recommendation.width >= requested.width
        && recommendation.height >= requested.height
        && recommendation.fps >= requested.fps
        && recommendation.bitrate_kbps < requested.bitrate_kbps)
        .then_some(recommendation.bitrate_kbps)
}

fn is_local(address: IpAddr) -> bool {
    match address.to_canonical() {
        IpAddr::V4(ip) => ip.is_loopback() || ip.is_private() || ip.is_link_local(),
        IpAddr::V6(ip) => ip.is_loopback() || ip.is_unique_local() || ip.is_unicast_link_local(),
    }
}

#[derive(Clone, Copy)]
pub struct Recovery {
    pub mode: VideoMode,
    pub ceiling_kbps: i32,
}

impl Recovery {
    pub fn for_mode(mode: VideoMode) -> Option<Self> {
        if mode.bitrate_kbps <= 1_000 {
            return None;
        }
        let (width, height) = if mode.width > 960 && mode.height > 540 {
            (960, 540)
        } else {
            (mode.width, mode.height)
        };
        Some(Self {
            mode: VideoMode {
                width,
                height,
                fps: mode.fps.min(30),
                bitrate_kbps: 1_000,
            },
            ceiling_kbps: mode.bitrate_kbps.min(4_000),
        })
    }
}
