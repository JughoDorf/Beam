use ring::aead::{AES_128_GCM, Aad, LessSafeKey, Nonce, Tag, UnboundKey};
use std::{
    ffi::{CStr, c_char},
    io::Write,
    slice,
};

const HEADER: usize = 24;
const ENCRYPTED: u32 = 1 << 31;
pub(super) const MAX_REQUEST: usize = 4096;

#[repr(C)]
#[derive(Default)]
struct AudioLayout {
    channels: i32,
    streams: i32,
    coupled: i32,
    mapping: [u8; 8],
}

fn surround_layout(channels: i32, layout: &[u8]) -> Option<AudioLayout> {
    let count = match channels {
        6 => 6,
        8 => 8,
        _ => return None,
    };
    if layout.len() != count + 3 || layout[0] != b'0' + count as u8 {
        return None;
    }
    let streams = layout[1].checked_sub(b'0')?;
    let coupled = layout[2].checked_sub(b'0')?;
    if coupled > streams || i32::from(streams) + i32::from(coupled) != channels {
        return None;
    }
    let mut result = AudioLayout {
        channels,
        streams: streams.into(),
        coupled: coupled.into(),
        mapping: [0; 8],
    };
    for (digit, channel) in layout[3..].iter().zip(&mut result.mapping) {
        let value = digit.checked_sub(b'0')?;
        if usize::from(value) >= count {
            return None;
        }
        *channel = value;
    }
    Some(result)
}

/// Nonempty `layout` is readable for `length` bytes, and `output` is writable.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_surround_layout(
    channels: i32,
    layout: *const u8,
    length: usize,
    output: &mut AudioLayout,
) -> bool {
    if layout.is_null() || !matches!(length, 9 | 11) {
        return false;
    }
    let Some(result) = surround_layout(channels, unsafe { slice::from_raw_parts(layout, length) })
    else {
        return false;
    };
    *output = result;
    true
}

#[repr(C)]
struct DescribeAudio {
    channels: u8,
    streams: u8,
    coupled: u8,
    rotate_mapping: bool,
    mapping: [u8; 8],
}

#[repr(C)]
struct DescribeVideo {
    features: u32,
    encryption_supported: u32,
    encryption_requested: u32,
    reference_invalidation: bool,
    hevc: bool,
    av1: bool,
}

fn describe(
    mut output: &mut [u8],
    video: &DescribeVideo,
    audio: &[DescribeAudio],
    surround: &[u8],
) -> std::io::Result<usize> {
    let capacity = output.len();
    writeln!(output, "a=x-ss-general.featureFlags:{}", video.features)?;
    writeln!(
        output,
        "a=x-ss-general.encryptionSupported:{}",
        video.encryption_supported
    )?;
    writeln!(
        output,
        "a=x-ss-general.encryptionRequested:{}",
        video.encryption_requested
    )?;
    for (enabled, line) in [
        (
            video.reference_invalidation,
            b"a=x-nv-video[0].refPicInvalidation:1\n".as_slice(),
        ),
        (video.hevc, b"sprop-parameter-sets=AAAAAU\n"),
        (video.av1, b"a=rtpmap:98 AV1/90000\n"),
    ] {
        if enabled {
            output.write_all(line)?;
        }
    }
    const SURROUND_PREFIX: &[u8] = b"a=fmtp:97 surround-params=";
    if !surround.is_empty() {
        for _ in 0..2 {
            output.write_all(SURROUND_PREFIX)?;
            output.write_all(surround)?;
            output.write_all(b"\n")?;
        }
    }
    for stream in audio {
        output.write_all(SURROUND_PREFIX)?;
        write!(
            output,
            "{}{}{}",
            stream.channels, stream.streams, stream.coupled
        )?;
        let mut mapping = stream.mapping;
        let channels = usize::from(stream.channels).min(mapping.len());
        if stream.rotate_mapping && channels > 3 {
            // Moonlight compensates for GameStream's normal-quality channel order.
            mapping[3..channels].rotate_left(1);
        }
        let digits = mapping.map(|channel| b'0'.wrapping_add(channel));
        output.write_all(&digits[..channels])?;
        output.write_all(b"\n")?;
    }
    Ok(capacity - output.len())
}

/// Output and inputs are valid for their declared lengths and disjoint.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_describe(
    output: *mut u8,
    capacity: usize,
    video: &DescribeVideo,
    audio: &[DescribeAudio; 6],
    surround: *const u8,
    surround_length: usize,
) -> usize {
    if surround_length > MAX_REQUEST {
        return 0;
    }
    let output = unsafe { slice::from_raw_parts_mut(output, capacity) };
    let surround = if surround_length == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(surround, surround_length) }
    };
    describe(output, video, audio, surround).unwrap_or(0)
}

// Required values have no default. Optional values match the GameStream
// defaults applied by the native host for older clients.
const ANNOUNCE_FIELDS: [(&str, Option<i32>); 24] = [
    ("x-nv-audio.surround.numChannels", None),
    ("x-nv-audio.surround.channelMask", None),
    ("x-nv-aqos.packetDuration", Some(5)),
    ("x-nv-audio.surround.AudioQuality", None),
    ("x-nv-general.useReliableUdp", Some(1)),
    ("x-nv-video[0].packetSize", None),
    ("x-nv-vqos[0].fec.minRequiredFecPackets", Some(0)),
    ("x-ml-general.featureFlags", Some(0)),
    ("x-nv-aqos.qosTrafficType", Some(4)),
    ("x-nv-vqos[0].qosTrafficType", Some(5)),
    ("x-ss-general.encryptionEnabled", Some(0)),
    ("x-nv-general.featureFlags", Some(135)),
    ("x-nv-video[0].clientViewportHt", None),
    ("x-nv-video[0].clientViewportWd", None),
    ("x-nv-video[0].maxFPS", None),
    ("x-nv-vqos[0].bw.maximumBitrateKbps", None),
    ("x-nv-video[0].videoEncoderSlicesPerFrame", None),
    ("x-nv-video[0].maxNumReferenceFrames", None),
    ("x-nv-video[0].encoderCscMode", Some(0)),
    ("x-nv-vqos[0].bitStreamFormat", Some(0)),
    ("x-nv-video[0].dynamicRangeMode", Some(0)),
    ("x-ss-video[0].chromaSamplingType", Some(0)),
    ("x-ss-video[0].intraRefresh", Some(0)),
    ("x-ml-video.configuredBitrateKbps", Some(0)),
];
const ANNOUNCE_COUNT: usize = ANNOUNCE_FIELDS.len();

fn announce(payload: &[u8]) -> Option<[i32; ANNOUNCE_COUNT]> {
    let mut seen = [false; ANNOUNCE_COUNT];
    let mut values = [None; ANNOUNCE_COUNT];
    for (value, (_, default)) in values.iter_mut().zip(ANNOUNCE_FIELDS) {
        *value = default;
    }
    for line in payload.split(|byte| matches!(byte, b'\r' | b'\n')) {
        let Some(attribute) = line.strip_prefix(b"a=") else {
            continue;
        };
        let Some(separator) = attribute.iter().position(|byte| *byte == b':') else {
            continue;
        };
        let (name, value) = attribute.split_at(separator);
        let Some(index) = ANNOUNCE_FIELDS
            .iter()
            .position(|(field, _)| field.as_bytes() == name)
        else {
            continue;
        };
        if !seen[index] {
            let number = str::from_utf8(&value[1..])
                .ok()?
                .trim_ascii()
                .parse::<i32>()
                .ok()?;
            values[index] = Some(number);
            seen[index] = true;
        }
    }
    let mut output = [0; ANNOUNCE_COUNT];
    for (field, value) in output.iter_mut().zip(values) {
        *field = value?;
    }
    Some(output)
}

#[cfg(test)]
#[test]
fn announce_keeps_legacy_defaults_and_first_occurrence() {
    let mut payload = ANNOUNCE_FIELDS
        .iter()
        .filter(|(_, default)| default.is_none())
        .map(|(field, _)| format!("a={field}:60\r\n"))
        .collect::<String>();
    payload.push_str("a=x-nv-video[0].maxFPS:120\r\na=x-nv-video[0].packetSize:1024\r\na=x-ss-general.encryptionEnabled:7");
    let values = announce(payload.as_bytes()).unwrap();
    assert_eq!(values[2], 5);
    assert_eq!(values[4], 1);
    assert_eq!(values[10], 7);
    assert_eq!(values[14], 60);
    assert_eq!(values[23], 0);
    assert!(
        announce(
            payload
                .replace("encryptionEnabled:7", "encryptionEnabled:7x")
                .as_bytes()
        )
        .is_none()
    );
    assert!(announce(b"a=x-nv-video[0].maxFPS:60\r\n").is_none());
}

/// The input must cover `len` bytes and `output` must hold 24 writable i32 values.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_announce(
    data: *const u8,
    len: usize,
    output: *mut [i32; ANNOUNCE_COUNT],
) -> bool {
    if data.is_null() || output.is_null() || !(1..=MAX_REQUEST).contains(&len) {
        return false;
    }
    let Some(values) = announce(unsafe { slice::from_raw_parts(data, len) }) else {
        return false;
    };
    unsafe { output.write(values) };
    true
}

#[derive(Default)]
#[repr(C)]
struct Span {
    offset: usize,
    length: usize,
}

#[derive(Default)]
#[repr(C)]
pub struct Request {
    command: Span,
    target: Span,
    host: Span,
    payload: Span,
    sequence: i32,
}

impl Request {
    pub(super) fn is_announce(&self, bytes: &[u8]) -> bool {
        let start = self.command.offset;
        bytes.get(start..start + self.command.length) == Some(b"ANNOUNCE")
    }
}

fn parse(bytes: &[u8]) -> Result<Option<Request>, ()> {
    let Some(header_length) = bytes.windows(4).position(|window| window == b"\r\n\r\n") else {
        return if bytes.len() < MAX_REQUEST {
            Ok(None)
        } else {
            Err(())
        };
    };
    let header = str::from_utf8(&bytes[..header_length]).map_err(|_| ())?;
    if header.contains('\0') {
        return Err(());
    }
    let span = |part: &str| Span {
        offset: part.as_ptr() as usize - header.as_ptr() as usize,
        length: part.len(),
    };
    let mut lines = header.split("\r\n");
    let mut first = lines.next().ok_or(())?.split_ascii_whitespace();
    let command = span(first.next().ok_or(())?);
    let target = span(first.next().ok_or(())?);
    if !matches!(first.next(), Some("RTSP/1.0" | "RTSP/1.1")) || first.next().is_some() {
        return Err(());
    }
    let mut request = Request {
        command,
        target,
        ..Request::default()
    };
    let mut sequence = None;
    let mut length = None;
    for line in lines {
        let (name, value) = line.split_once(':').ok_or(())?;
        let value = value.trim_ascii();
        if name.eq_ignore_ascii_case("CSeq") {
            if sequence.is_some() {
                return Err(());
            }
            sequence = Some(
                value
                    .parse::<i32>()
                    .ok()
                    .filter(|seq| *seq >= 0)
                    .ok_or(())?,
            );
        } else if name.eq_ignore_ascii_case("Content-Length") {
            if length.is_some() {
                return Err(());
            }
            length = Some(value.parse::<usize>().map_err(|_| ())?);
        } else if name.eq_ignore_ascii_case("Host") {
            request.host = span(value);
        }
    }
    request.sequence = sequence.ok_or(())?;
    let offset = header_length + 4;
    let length = length.unwrap_or(0);
    if offset
        .checked_add(length)
        .filter(|&end| end <= MAX_REQUEST)
        .is_none()
    {
        return Err(());
    }
    if bytes.len() < offset + length {
        return Ok(None);
    }
    if bytes.len() != offset + length {
        return Err(());
    }
    request.payload = Span { offset, length };
    Ok(Some(request))
}

fn key(bytes: &[u8]) -> Result<LessSafeKey, ()> {
    Ok(LessSafeKey::new(
        UnboundKey::new(&AES_128_GCM, bytes).map_err(|_| ())?,
    ))
}

fn nonce(sequence: u32, origin: u8) -> Nonce {
    let mut nonce = [0; 12];
    nonce[..4].copy_from_slice(&sequence.to_le_bytes());
    nonce[10] = origin;
    nonce[11] = b'R';
    Nonce::assume_unique_for_key(nonce)
}

fn encrypted_body<'a>(bytes: &'a mut [u8], key_bytes: &[u8]) -> Result<Option<&'a mut [u8]>, ()> {
    if bytes.len() < HEADER {
        return Ok(None);
    }
    let (header, body) = bytes.split_at_mut(HEADER);
    let flags = u32::from_be_bytes(header[..4].try_into().unwrap());
    let length = (flags & !ENCRYPTED) as usize;
    if flags & ENCRYPTED == 0 || length == 0 || length > MAX_REQUEST - HEADER {
        return Err(());
    }
    if body.len() < length {
        return Ok(None);
    }
    if body.len() != length {
        return Err(());
    }
    let sequence = u32::from_be_bytes(header[4..8].try_into().unwrap());
    let tag = Tag::try_from(&header[8..]).map_err(|_| ())?;
    let plaintext = key(key_bytes)?
        .open_in_place_separate_tag(nonce(sequence, b'C'), Aad::empty(), tag, body, 0..)
        .map_err(|_| ())?;
    Ok(Some(plaintext))
}

pub(super) fn parse_request(
    bytes: &mut [u8],
    key: Option<&[u8; 16]>,
) -> Result<Option<Request>, ()> {
    let Some(key) = key else { return parse(bytes) };
    let Some(body) = encrypted_body(bytes, key)? else {
        return Ok(None);
    };
    let mut request = parse(body)?.ok_or(())?;
    for span in [
        &mut request.command,
        &mut request.target,
        &mut request.host,
        &mut request.payload,
    ] {
        span.offset += HEADER;
    }
    Ok(Some(request))
}

fn seal(message: &mut [u8], key_bytes: &[u8], sequence: u32, origin: u8) -> Result<(), ()> {
    let length = message.len().checked_sub(HEADER).ok_or(())?;
    if length == 0 || length >= ENCRYPTED as usize {
        return Err(());
    }
    let (header, body) = message.split_at_mut(HEADER);
    let tag = key(key_bytes)?
        .seal_in_place_separate_tag(nonce(sequence, origin), Aad::empty(), body)
        .map_err(|_| ())?;
    header[..4].copy_from_slice(&(ENCRYPTED | length as u32).to_be_bytes());
    header[4..8].copy_from_slice(&sequence.to_be_bytes());
    header[8..].copy_from_slice(tag.as_ref());
    Ok(())
}

#[repr(C)]
pub(super) struct ResponseHeader {
    name: *const c_char,
    value: *const c_char,
}

/// Each header must refer to two valid, terminated C strings.
unsafe fn write_response(
    mut output: &mut [u8],
    status: u16,
    reason: &CStr,
    sequence: i32,
    headers: &[ResponseHeader],
    body: &[u8],
) -> std::io::Result<usize> {
    let capacity = output.len();
    write!(output, "RTSP/1.0 {status} ")?;
    output.write_all(reason.to_bytes())?;
    output.write_all(b"\r\n")?;
    if sequence >= 0 {
        write!(output, "CSeq: {sequence}\r\n")?;
    }
    for header in headers {
        let name = unsafe { CStr::from_ptr(header.name) };
        let value = unsafe { CStr::from_ptr(header.value) };
        output.write_all(name.to_bytes())?;
        output.write_all(b": ")?;
        output.write_all(value.to_bytes())?;
        output.write_all(b"\r\n")?;
    }
    output.write_all(b"\r\n")?;
    output.write_all(body)?;
    Ok(capacity - output.len())
}

pub(super) struct Reply {
    buffer: [u8; MAX_REQUEST],
    size: usize,
}

impl Reply {
    pub(super) fn new() -> Self {
        Self {
            buffer: [0; MAX_REQUEST],
            size: 0,
        }
    }

    pub(super) fn bytes(&self) -> &[u8] {
        &self.buffer[..self.size]
    }
}

/// All C strings are terminated, and each nonempty input range is valid for
/// its declared length. A null key selects plaintext. The counter belongs
/// to the launch and is accessed only from the serialized dispatch thread.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn beam_rtsp_reply_write(
    output: &mut Reply,
    status: u16,
    reason: *const c_char,
    sequence: i32,
    headers: *const ResponseHeader,
    count: usize,
    body: *const u8,
    body_length: usize,
    key: *const [u8; 16],
    counter: &mut u32,
) -> bool {
    output.size = 0;
    let reason = unsafe { CStr::from_ptr(reason) };
    let headers = if count == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(headers, count) }
    };
    let body = if body_length == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(body, body_length) }
    };
    let key = unsafe { key.as_ref() };
    let prefix = if key.is_some() { HEADER } else { 0 };
    let Ok(length) = (unsafe {
        write_response(
            &mut output.buffer[prefix..],
            status,
            reason,
            sequence,
            headers,
            body,
        )
    }) else {
        return false;
    };
    let size = prefix + length;
    if let Some(key) = key {
        let Some(next) = counter.checked_add(1) else {
            return false;
        };
        *counter = next;
        if seal(&mut output.buffer[..size], key, next, b'H').is_err() {
            return false;
        }
    }
    output.size = size;
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validates_opus_surround_layouts() {
        let layout = surround_layout(6, b"642012345").unwrap();
        assert_eq!(
            (layout.streams, layout.coupled, layout.mapping),
            (4, 2, [0, 1, 2, 3, 4, 5, 0, 0])
        );
        assert!(surround_layout(8, b"85301234567").is_some());
        assert!(surround_layout(6, b"624012345").is_none());
        assert!(surround_layout(6, b"642012346").is_none());
        assert!(surround_layout(8, b"642012345").is_none());
    }

    const KEY: [u8; 16] = [13; 16];
    const ANNOUNCE: &[u8] =
        b"ANNOUNCE rtsp://127.0.0.1 RTSP/1.0\r\nCSeq: 3\r\nHost: 0.0.0.0\r\nContent-length: 3\r\n\r\ns=x";

    #[test]
    fn describe_preserves_surround_order_and_codec_flags() {
        let video = DescribeVideo {
            features: 3,
            encryption_supported: 7,
            encryption_requested: 7,
            reference_invalidation: true,
            hevc: true,
            av1: true,
        };
        let audio = [DescribeAudio {
            channels: 8,
            streams: 5,
            coupled: 3,
            rotate_mapping: true,
            mapping: [0, 1, 2, 3, 4, 5, 6, 7],
        }];
        let mut buffer = [0; 320];
        let size = describe(&mut buffer, &video, &audio, b"642012345").unwrap();
        assert_eq!(&buffer[..size], b"a=x-ss-general.featureFlags:3\na=x-ss-general.encryptionSupported:7\na=x-ss-general.encryptionRequested:7\na=x-nv-video[0].refPicInvalidation:1\nsprop-parameter-sets=AAAAAU\na=rtpmap:98 AV1/90000\na=fmtp:97 surround-params=642012345\na=fmtp:97 surround-params=642012345\na=fmtp:97 surround-params=85301245673\n");
    }

    #[test]
    fn response_keeps_wire_headers_and_body() {
        let headers = [ResponseHeader {
            name: c"Transport".as_ptr(),
            value: c"server_port=48010".as_ptr(),
        }];
        let mut buffer = [0; 128];
        let len = unsafe { write_response(&mut buffer, 200, c"OK", 42, &headers, b"s=x") }.unwrap();
        assert_eq!(
            &buffer[..len],
            b"RTSP/1.0 200 OK\r\nCSeq: 42\r\nTransport: server_port=48010\r\n\r\ns=x"
        );
        assert!(
            unsafe { write_response(&mut buffer[..len - 1], 200, c"OK", 42, &headers, b"s=x") }
                .is_err()
        );
        let len =
            unsafe { write_response(&mut buffer, 400, c"BAD REQUEST", -1, &[], b"") }.unwrap();
        assert_eq!(&buffer[..len], b"RTSP/1.0 400 BAD REQUEST\r\n\r\n");
    }

    #[test]
    fn parses_split_rtsp_and_legacy_header_capitalization() {
        for split in 0..ANNOUNCE.len() {
            assert!(parse(&ANNOUNCE[..split]).unwrap().is_none());
        }
        let request = parse(ANNOUNCE).unwrap().unwrap();
        assert_eq!(request.sequence, 3);
        let contents = |span: Span| &ANNOUNCE[span.offset..span.offset + span.length];
        assert_eq!(contents(request.command), b"ANNOUNCE");
        assert_eq!(contents(request.host), b"0.0.0.0");
        assert_eq!(contents(request.payload), b"s=x");
    }

    #[test]
    fn refuses_ambiguous_or_oversized_request() {
        for bytes in [
            &b"OPTIONS / RTSP/1.0\r\nCSeq: 3\r\ncseq: 4\r\n\r\n"[..],
            b"OPTIONS / RTSP/1.0\r\nCSeq: 3\r\nContent-Length: 100000\r\n\r\n",
            b"OPTIONS / RTSP/1.0\r\nCSeq: 3\r\nContent-Length: 0\r\ncontent-length: 1\r\n\r\n",
        ] {
            assert!(parse(bytes).is_err());
        }
    }

    #[test]
    fn validates_encrypted_frame_before_parsing() {
        let mut frame = [vec![0; HEADER], ANNOUNCE.to_vec()].concat();
        seal(&mut frame, &KEY, 123, b'C').unwrap();
        assert!(
            encrypted_body(&mut frame[..HEADER + 1], &KEY)
                .unwrap()
                .is_none()
        );
        let mut corrupted = frame.clone();
        corrupted[8] ^= 1;
        assert!(encrypted_body(&mut corrupted, &KEY).is_err());
        let plaintext = encrypted_body(&mut frame, &KEY).unwrap().unwrap();
        assert_eq!(plaintext, ANNOUNCE);
    }
}
