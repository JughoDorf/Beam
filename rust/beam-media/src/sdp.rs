use std::{
    ffi::{CStr, c_char, c_void},
    io::Write,
    ptr, slice, str,
};

const CONTROL_ENCRYPTION: u32 = 1;
const VIDEO_ENCRYPTION: u32 = 2;
const AUDIO_ENCRYPTION: u32 = 4;
const CLIENT_WANTS_AUDIO_ENCRYPTION: u32 = 1;
const CLIENT_WANTS_VIDEO_ENCRYPTION: u32 = 2;
const VIDEO_ENCRYPTION_OVERHEAD: i32 = 32;
const H264: u32 = 0x0001;
const HEVC: u32 = 0x0100;
const AV1: u32 = 0x1000;
const HEVC_MASK: u32 = 0x0f00;
const AV1_MASK: u32 = 0xf000;
const HDR_MASK: u32 = 0xaa00;
const YUV444_MASK: u32 = 0xcc04;

#[repr(C)]
#[derive(Default)]
struct Config {
    version: [i32; 4],
    rtsp_version: i32,
    ipv6: bool,
    remote: bool,
    video_port: u16,
    rtsp_port: u16,
    width: i32,
    height: i32,
    fps: i32,
    packet_size: i32,
    bitrate: i32,
    refresh_x100: i32,
    video_format: u32,
    client_encryption: u32,
    supported_encryption: u32,
    requested_encryption: u32,
    audio_channels: u32,
    audio_mask: u32,
    colorspace: i32,
    color_range: i32,
    slices: u8,
    decoder_rfi: bool,
    hq_surround_supported: bool,
    slow_audio: bool,
    arbitrary_audio_duration: bool,
}

#[repr(C)]
#[derive(Default)]
struct Announcement {
    length: i32,
    packet_size: i32,
    encryption: u32,
    audio_duration: i32,
    high_quality_audio: bool,
    audio_encrypted: bool,
}

struct Attributes(Vec<u8>);

impl Attributes {
    fn value(&mut self, name: &str, value: impl std::fmt::Display) {
        write!(&mut self.0, "a={name}:{value} \r\n").unwrap();
    }
}

fn announce(config: &Config, address: &str) -> Option<(Vec<u8>, Announcement)> {
    let c = config;
    let [major, minor, build, host] = c.version;
    let version = (major, minor, build);
    let sunshine = host < 0;
    let modern = version >= (7, 1, 431);
    let wants_audio = c.client_encryption & CLIENT_WANTS_AUDIO_ENCRYPTION != 0;
    let wants_video = c.client_encryption & CLIENT_WANTS_VIDEO_ENCRYPTION != 0;
    let mut result = Announcement {
        packet_size: c.packet_size,
        ..Default::default()
    };
    let mut attrs = Attributes(Vec::with_capacity(2048));
    let family = if c.ipv6 { "IPv6" } else { "IPv4" };
    write!(
        &mut attrs.0,
        "v=0\r\no=android 0 {} IN {family} {address}\r\ns=NVIDIA Streaming Client\r\n",
        c.rtsp_version
    )
    .unwrap();

    if sunshine {
        attrs.value("x-ml-general.featureFlags", 3);
        result.encryption = c.supported_encryption & CONTROL_ENCRYPTION;
        for (bit, wanted) in [
            (VIDEO_ENCRYPTION, wants_video),
            (AUDIO_ENCRYPTION, wants_audio),
        ] {
            let advertised = if wanted {
                c.supported_encryption
            } else {
                c.requested_encryption
            };
            result.encryption |= advertised & bit;
        }
        attrs.value("x-ss-general.encryptionEnabled", result.encryption);
        attrs.value(
            "x-ss-video[0].chromaSamplingType",
            u8::from(c.video_format & YUV444_MASK != 0),
        );
    }
    if result.encryption & VIDEO_ENCRYPTION != 0 {
        if c.packet_size % 16 != 0 || c.packet_size <= VIDEO_ENCRYPTION_OVERHEAD {
            return None;
        }
        result.packet_size -= VIDEO_ENCRYPTION_OVERHEAD;
    }
    attrs.value("x-nv-video[0].clientViewportWd", c.width);
    attrs.value("x-nv-video[0].clientViewportHt", c.height);
    attrs.value("x-nv-video[0].maxFPS", c.fps);
    attrs.value("x-nv-video[0].packetSize", result.packet_size);
    attrs.value("x-nv-video[0].rateControlMode", 4);
    attrs.value("x-nv-video[0].timeoutLengthMs", 7000);
    attrs.value("x-nv-video[0].framesWithInvalidRefThreshold", 0);

    let mut adjusted = (f64::from(c.bitrate) * 0.80) as i32;
    if c.remote && adjusted > 500 {
        adjusted -= 500;
    }
    let adjusted = adjusted.min(100_000);
    if major >= 5 {
        for name in [
            "x-nv-video[0].initialBitrateKbps",
            "x-nv-video[0].initialPeakBitrateKbps",
            "x-nv-vqos[0].bw.minimumBitrateKbps",
            "x-nv-vqos[0].bw.maximumBitrateKbps",
        ] {
            attrs.value(name, adjusted);
        }
        if sunshine {
            attrs.value("x-ml-video.configuredBitrateKbps", c.bitrate);
        }
    } else {
        if c.remote {
            attrs.value("x-nv-video[0].averageBitrate", 4);
            attrs.value("x-nv-video[0].peakBitrate", 4);
        }
        attrs.value("x-nv-vqos[0].bw.minimumBitrate", adjusted);
        attrs.value("x-nv-vqos[0].bw.maximumBitrate", adjusted);
    }
    attrs.value("x-nv-vqos[0].fec.enable", 1);
    attrs.value("x-nv-vqos[0].videoQualityScoreUpdateTime", 5000);
    attrs.value("x-nv-vqos[0].qosTrafficType", if c.remote { 0 } else { 5 });
    attrs.value("x-nv-aqos.qosTrafficType", if c.remote { 0 } else { 4 });

    match major {
        3 => {
            attrs.value("x-nv-general.serverAddress", address);
            // The old protocol uses these four raw big-endian bytes per field.
            attrs.value("x-nv-general.featureFlags", "BwAA");
            for index in 0..4 {
                attrs.value(&format!("x-nv-video[{index}].transferProtocol"), "AQAA");
            }
            for index in 0..4 {
                attrs.value(
                    &format!("x-nv-video[{index}].rateControlMode"),
                    if index == 0 { "BAAA" } else { "BQAA" },
                );
            }
            attrs.value("x-nv-vqos[0].bw.flags", 14083);
            for index in 0..4 {
                attrs.value(
                    &format!("x-nv-vqos[{index}].videoQosMaxConsecutiveDrops"),
                    0,
                );
            }
        }
        4 => attrs.value(
            "x-nv-general.serverAddress",
            format_args!("rtsp://{address}:{}", c.rtsp_port),
        ),
        _ => {
            if modern {
                result.audio_encrypted = wants_audio || result.encryption & AUDIO_ENCRYPTION != 0;
                attrs.value(
                    "x-nv-general.featureFlags",
                    if result.audio_encrypted { 0xa7 } else { 0x87 },
                );
                attrs.value("x-nv-general.useReliableUdp", 13);
                attrs.value("x-nv-vqos[0].fec.minRequiredFecPackets", 2);
                attrs.value("x-nv-vqos[0].bllFec.enable", 0);
            } else {
                attrs.value("x-nv-general.useReliableUdp", 1);
                attrs.value("x-nv-ri.useControlChannel", 1);
                let repair = if c.width >= 3840 && c.height >= 2160 {
                    5
                } else {
                    20
                };
                attrs.value("x-nv-vqos[0].fec.repairPercent", repair);
            }
            let drc = version >= (7, 1, 446) && (c.width < 720 || c.height < 540);
            attrs.value("x-nv-vqos[0].drc.enable", u8::from(drc));
            if drc {
                attrs.value("x-nv-vqos[0].drc.tableType", 2);
            }
            attrs.value("x-nv-general.enableRecoveryMode", 0);
        }
    }

    if major >= 4 {
        attrs.value("x-nv-video[0].videoEncoderSlicesPerFrame", c.slices.max(1));
        if c.video_format & AV1_MASK != 0 {
            attrs.value("x-nv-vqos[0].bitStreamFormat", 2);
        } else {
            let hevc = c.video_format & HEVC_MASK != 0;
            attrs.value("x-nv-clientSupportHevc", u8::from(hevc));
            attrs.value("x-nv-vqos[0].bitStreamFormat", u8::from(hevc));
            if hevc && version < (7, 1, 408) {
                attrs.value("x-nv-video[0].encoderFeatureSetting", 0);
            }
        }
        if major >= 7 {
            attrs.value(
                "x-nv-video[0].dynamicRangeMode",
                u8::from(c.video_format & HDR_MASK != 0),
            );
            attrs.value(
                "x-nv-video[0].maxNumReferenceFrames",
                u8::from(!c.decoder_rfi),
            );
            attrs.value("x-nv-video[0].clientRefreshRateX100", c.refresh_x100);
        }
        attrs.value("x-nv-audio.surround.numChannels", c.audio_channels);
        attrs.value("x-nv-audio.surround.channelMask", c.audio_mask);
        attrs.value("x-nv-audio.surround.enable", u8::from(c.audio_channels > 2));
    }
    result.audio_duration = 5;
    if major >= 7 {
        result.high_quality_audio =
            c.bitrate >= 15_000 && c.audio_channels > 2 && c.hq_surround_supported && !c.slow_audio;
        if !result.high_quality_audio
            && (c.slow_audio || (c.arbitrary_audio_duration && c.bitrate < 5000))
        {
            result.audio_duration = 10;
        }
        attrs.value(
            "x-nv-audio.surround.AudioQuality",
            u8::from(result.high_quality_audio),
        );
        attrs.value("x-nv-aqos.packetDuration", result.audio_duration);
        attrs.value(
            "x-nv-video[0].encoderCscMode",
            (c.colorspace << 1) | c.color_range,
        );
    }
    let video_port = if major < 4 { 47996 } else { c.video_port };
    write!(&mut attrs.0, "t=0 0\r\nm=video {video_port}  \r\n").unwrap();
    result.length = attrs.0.len() as i32;
    Some((attrs.0, result))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_sdp_announce(
    config: &Config,
    address: *const c_char,
    allocate: unsafe extern "C" fn(usize) -> *mut c_void,
    output: &mut Announcement,
) -> *mut c_char {
    let Ok(address) = unsafe { CStr::from_ptr(address) }.to_str() else {
        return ptr::null_mut();
    };
    let Some((payload, result)) = announce(config, address) else {
        return ptr::null_mut();
    };
    let pointer = unsafe { allocate(payload.len() + 1) }.cast::<u8>();
    if !pointer.is_null() {
        unsafe {
            ptr::copy_nonoverlapping(payload.as_ptr(), pointer, payload.len());
            pointer.add(payload.len()).write(0);
        }
        *output = result;
    }
    pointer.cast()
}

#[repr(C)]
#[derive(Default)]
struct Opus {
    sample_rate: i32,
    channels: i32,
    streams: i32,
    coupled: i32,
    samples_per_frame: i32,
    mapping: [u8; 8],
}

#[repr(C)]
#[derive(Default)]
struct Description {
    video_format: u32,
    features: u32,
    encryption_supported: u32,
    encryption_requested: u32,
    reference_invalidation: bool,
    high_quality_surround: bool,
    normal: Opus,
    high: Opus,
}

fn contains(haystack: &[u8], needle: &[u8]) -> bool {
    haystack.windows(needle.len()).any(|part| part == needle)
}

fn preferred(client: u32, host: u32, profiles: &[(u32, u32)], base: u32) -> u32 {
    profiles
        .iter()
        .find_map(|&(video, server)| (client & video != 0 && host & server != 0).then_some(video))
        .unwrap_or(base)
}

fn parse_opus(digits: &[u8], channels: usize) -> Option<Opus> {
    let digits = digits.get(..2 + channels)?;
    if !digits.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let streams = digits[0] - b'0';
    let coupled = digits[1] - b'0';
    let mut mapping = [0; 8];
    for (out, &digit) in mapping.iter_mut().zip(&digits[2..]) {
        *out = digit - b'0';
    }
    if streams == 0
        || coupled > streams
        || streams + coupled != channels as u8
        || mapping[..channels]
            .iter()
            .any(|&channel| channel >= streams + coupled)
    {
        return None;
    }
    Some(Opus {
        sample_rate: 48_000,
        channels: channels as i32,
        streams: i32::from(streams),
        coupled: i32::from(coupled),
        mapping,
        ..Default::default()
    })
}

fn number(value: &[u8]) -> Option<u32> {
    let text = str::from_utf8(value).ok()?.trim_ascii();
    let (negative, unsigned) = text.strip_prefix('-').map_or((false, text), |n| (true, n));
    let unsigned = unsigned.strip_prefix('+').unwrap_or(unsigned);
    let parsed = if let Some(hex) = unsigned
        .strip_prefix("0x")
        .or_else(|| unsigned.strip_prefix("0X"))
    {
        u32::from_str_radix(hex, 16)
    } else if unsigned.len() > 1 && unsigned.starts_with('0') {
        u32::from_str_radix(unsigned, 8)
    } else {
        unsigned.parse()
    }
    .ok()?;
    Some(if negative {
        parsed.wrapping_neg()
    } else {
        parsed
    })
}

fn describe(
    payload: &[u8],
    client_formats: u32,
    host_formats: u32,
    channels: usize,
) -> Option<Description> {
    if !(2..=8).contains(&channels) {
        return None;
    }
    let mut out = Description {
        video_format: if client_formats & AV1_MASK != 0 && contains(payload, b"AV1/90000") {
            preferred(
                client_formats,
                host_formats,
                &[(0x8000, 0x400000), (0x2000, 0x020000), (0x4000, 0x200000)],
                AV1,
            )
        } else if client_formats & HEVC_MASK != 0
            && contains(payload, b"sprop-parameter-sets=AAAAAU")
        {
            preferred(
                client_formats,
                host_formats,
                &[(0x0800, 0x100000), (0x0200, 0x000200), (0x0400, 0x080000)],
                HEVC,
            )
        } else {
            preferred(client_formats, host_formats, &[(0x0004, 0x040000)], H264)
        },
        reference_invalidation: contains(payload, b"x-nv-video[0].refPicInvalidation"),
        high: Opus {
            sample_rate: 48_000,
            ..Default::default()
        },
        ..Default::default()
    };
    let mut opus = payload.split(|&byte| byte == b'\n').filter_map(|line| {
        let data = line.strip_prefix(b"a=fmtp:97 surround-params=")?;
        let (&count, layout) = data.split_first()?;
        (usize::from(count.wrapping_sub(b'0')) == channels).then_some(layout)
    });
    out.normal = match (channels, opus.next()) {
        (2, _) => parse_opus(b"1101", 2)?,
        (_, Some(digits)) => {
            let mut normal = parse_opus(digits, channels)?;
            if matches!(channels, 6 | 8) {
                normal.mapping[3..channels].rotate_right(1);
            }
            if let Some(high) = opus.next() {
                out.high = parse_opus(high, channels)?;
                out.high_quality_surround = true;
            }
            normal
        }
        (6, None) => parse_opus(b"42041523", 6)?,
        _ => return None,
    };
    let attribute = |name: &[u8]| {
        payload
            .split(|&byte| byte == b'\n')
            .find_map(|line| line.strip_prefix(name))
            .and_then(number)
            .unwrap_or_default()
    };
    out.features = attribute(b"a=x-ss-general.featureFlags:");
    out.encryption_supported = attribute(b"a=x-ss-general.encryptionSupported:");
    out.encryption_requested = attribute(b"a=x-ss-general.encryptionRequested:");
    Some(out)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_sdp_describe(
    payload: *const u8,
    length: usize,
    client_formats: u32,
    host_formats: u32,
    channels: u32,
    output: &mut Description,
) -> bool {
    if payload.is_null() || length == 0 || length > 1024 * 1024 {
        return false;
    }
    let payload = unsafe { slice::from_raw_parts(payload, length) };
    let Some(parsed) = describe(payload, client_formats, host_formats, channels as usize) else {
        return false;
    };
    *output = parsed;
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    fn config() -> Config {
        Config {
            version: [7, 1, 431, -1],
            rtsp_version: 14,
            video_port: 47998,
            rtsp_port: 48010,
            width: 1920,
            height: 1080,
            fps: 60,
            packet_size: 1024,
            bitrate: 9000,
            video_format: HEVC,
            audio_channels: 2,
            audio_mask: 3,
            ..Default::default()
        }
    }

    #[test]
    fn announces_encryption_packet_size_and_remote_bandwidth() {
        let mut config = config();
        config.remote = true;
        config.ipv6 = true;
        config.client_encryption = CLIENT_WANTS_AUDIO_ENCRYPTION;
        config.supported_encryption = CONTROL_ENCRYPTION | VIDEO_ENCRYPTION | AUDIO_ENCRYPTION;
        config.requested_encryption = VIDEO_ENCRYPTION;
        let (wire, result) = announce(&config, "[::1]").unwrap();
        let wire = str::from_utf8(&wire).unwrap();
        assert!(wire.starts_with("v=0\r\no=android 0 14 IN IPv6 [::1]\r\n"));
        assert!(wire.contains("a=x-ss-general.encryptionEnabled:7 \r\n"));
        assert!(wire.contains("a=x-nv-video[0].packetSize:992 \r\n"));
        assert!(wire.contains("a=x-nv-video[0].initialBitrateKbps:6700 \r\n"));
        assert!(wire.contains("a=x-nv-vqos[0].qosTrafficType:0 \r\n"));
        assert!(wire.contains("a=x-nv-general.featureFlags:167 \r\n"));
        assert!(wire.ends_with("t=0 0\r\nm=video 47998  \r\n"));
        assert_eq!(result.packet_size, 992);
        assert!(result.audio_encrypted);
    }

    #[test]
    fn retains_legacy_wire_fields_and_surround_selection() {
        let mut config = config();
        config.version = [3, 22, 0, 0];
        let (wire, result) = announce(&config, "127.0.0.1").unwrap();
        assert!(contains(&wire, b"a=x-nv-general.featureFlags:BwAA \r\n"));
        assert!(contains(
            &wire,
            b"a=x-nv-video[3].transferProtocol:AQAA \r\n"
        ));
        assert!(wire.ends_with(b"m=video 47996  \r\n"));
        assert_eq!(result.audio_duration, 5);

        config.version = [7, 1, 446, 0];
        config.audio_channels = 6;
        config.bitrate = 15_000;
        config.hq_surround_supported = true;
        assert!(announce(&config, "127.0.0.1").unwrap().1.high_quality_audio);
        config.slow_audio = true;
        let (_, result) = announce(&config, "127.0.0.1").unwrap();
        assert!(!result.high_quality_audio);
        assert_eq!(result.audio_duration, 10);
    }

    #[test]
    fn describes_peer_codecs_flags_and_both_opus_layouts() {
        let payload = b"a=rtpmap:98 AV1/90000\r\na=fmtp:96 sprop-parameter-sets=AAAAAU\r\n\
a=x-nv-video[0].refPicInvalidation:1\r\na=x-ss-general.encryptionSupported:0x7\r\n\
a=x-ss-general.featureFlags:03\r\na=x-ss-general.featureFlags:8\r\n\
a=fmtp:97 surround-params=642012453\r\na=fmtp:97 surround-params=660012345\r\n";
        let description = describe(payload, AV1 | 0x2000 | HEVC, 0x020000, 6).unwrap();
        assert_eq!(description.video_format, 0x2000);
        assert_eq!(description.features, 3);
        assert_eq!(description.encryption_supported, 7);
        assert!(description.reference_invalidation);
        assert!(description.high_quality_surround);
        assert_eq!(description.normal.mapping[..6], [0, 1, 2, 3, 4, 5]);
        assert_eq!(description.high.streams, 6);
        assert_eq!(describe(payload, HEVC, 0, 2).unwrap().video_format, HEVC);
        assert_eq!(describe(payload, H264, 0, 2).unwrap().video_format, H264);
        assert!(describe(b"a=fmtp:97 surround-params=64201245\r\n", H264, 0, 6).is_none());
        assert!(describe(b"v=0\r\n", H264, 0, 6).is_some());
        assert!(describe(b"v=0\r\n", H264, 0, 8).is_none());
    }

    #[test]
    fn restores_the_eight_channel_order_from_normal_quality_description() {
        let payload =
            b"a=fmtp:97 surround-params=85301245673\r\na=fmtp:97 surround-params=88001234567\r\n";
        let description = describe(payload, H264, 0, 8).unwrap();
        assert_eq!(description.normal.mapping, [0, 1, 2, 3, 4, 5, 6, 7]);
        assert_eq!(description.high.mapping, description.normal.mapping);
    }
}
