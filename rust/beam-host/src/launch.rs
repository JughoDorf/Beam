use std::sync::atomic::{AtomicU32, Ordering};

use ring::rand::{SecureRandom, SystemRandom};
use zeroize::Zeroizing;

use crate::server_info::Text;

static SESSION_COUNTER: AtomicU32 = AtomicU32::new(0);
const FALLBACK_MODE: (i32, i32, i32) = (1920, 1080, 60_000);
const HEX: &[u8; 16] = b"0123456789ABCDEF";

#[repr(C)]
struct Query {
    mode: Text,
    key: Text,
    key_id: Text,
    core_version: Text,
    local_audio: Text,
    surround_info: Text,
    gamepad_map: Text,
    scale: Text,
    sops: Text,
    hdr: Text,
    virtual_display: Text,
    recovery_kbps: Text,
    remote: bool,
    use_requested_audio: bool,
    host_audio: bool,
    force_virtual: bool,
}

#[repr(C)]
struct Prepared {
    key: [u8; 16],
    iv: [u8; 16],
    ping_payload: [u8; 16],
    id: u32,
    control_data: u32,
    width: i32,
    height: i32,
    fps: i32,
    surround_info: i32,
    gamepad_map: i32,
    scale: u32,
    recovery_kbps: i32,
    host_audio: bool,
    rtsp_encrypted: bool,
    sops: bool,
    hdr: bool,
    virtual_display: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u16)]
enum PrepareError {
    Parameters = 400,
    Random = 503,
}

fn mode(value: &str) -> Option<(i32, i32, i32)> {
    let mut parts = value.split('x');
    let width = parts.next()?.trim().parse().ok()?;
    let height = parts.next()?.trim().parse().ok()?;
    let rate: f64 = parts.next()?.trim().parse().ok()?;
    let fps = if rate < 1000.0 { rate * 1000.0 } else { rate };
    // Zero FPS is a valid GameStream value for clients using the host default.
    (width >= 0 && height >= 0 && (0.0..=f64::from(i32::MAX)).contains(&fps))
        .then_some((width, height, fps as i32))
}

fn number(value: &str) -> Result<i64, PrepareError> {
    if value.is_empty() {
        return Ok(0);
    }
    value.parse().map_err(|_| PrepareError::Parameters)
}

fn key_id(value: &str) -> Result<u32, PrepareError> {
    value
        .parse::<u32>()
        .or_else(|_| value.parse::<i32>().map(|signed| signed as u32))
        .map_err(|_| PrepareError::Parameters)
}

fn session_key(value: &str) -> Result<Zeroizing<[u8; 16]>, PrepareError> {
    if value.len() != 32 {
        return Err(PrepareError::Parameters);
    }
    let mut output = Zeroizing::new([0_u8; 16]);
    for (out, digits) in output.iter_mut().zip(value.as_bytes().chunks_exact(2)) {
        let hi = char::from(digits[0])
            .to_digit(16)
            .ok_or(PrepareError::Parameters)?;
        let lo = char::from(digits[1])
            .to_digit(16)
            .ok_or(PrepareError::Parameters)?;
        *out = (hi * 16 + lo) as u8;
    }
    Ok(output)
}

fn ping_payload(seed: &[u8]) -> [u8; 16] {
    let mut payload = [0; 16];
    for (digits, byte) in payload.chunks_exact_mut(2).zip(seed.iter().rev()) {
        digits[0] = HEX[usize::from(byte >> 4)];
        digits[1] = HEX[usize::from(byte & 15)];
    }
    payload
}

unsafe fn read<'a>(field: &'a Text, default: &'a str) -> Result<&'a str, PrepareError> {
    if field.is_missing() {
        Ok(default)
    } else {
        unsafe { field.read() }.map_err(|_| PrepareError::Parameters)
    }
}

impl Query {
    unsafe fn prepare(&self) -> Result<Prepared, PrepareError> {
        let read = |field, default| unsafe { read(field, default) };
        let (width, height, fps) = mode(read(&self.mode, "")?).unwrap_or(FALLBACK_MODE);
        let host_audio = if self.use_requested_audio {
            number(read(&self.local_audio, "0")?)? != 0
        } else {
            self.host_audio
        };
        let surround_info = number(read(&self.surround_info, "196610")?)? as i32;
        let gamepad_map = number(read(&self.gamepad_map, "0")?)? as i32;
        let scale = number(read(&self.scale, "100")?)? as u32;
        let sops = number(read(&self.sops, "0")?)? != 0;
        let hdr = number(read(&self.hdr, "0")?)? != 0;
        let virtual_display = number(read(&self.virtual_display, "0")?)? != 0 || self.force_virtual;
        let recovery_kbps = read(&self.recovery_kbps, "")?
            .parse::<i32>()
            .ok()
            .filter(|value| (1_001..=4_000).contains(value))
            .unwrap_or_default();

        let mut iv = [0; 16];
        let mut seed = [0; 12];
        let rtsp_encrypted = self.remote && number(read(&self.core_version, "0")?)? >= 1;
        let key = if self.remote {
            let key = session_key(read(&self.key, "")?)?;
            iv[..4].copy_from_slice(&key_id(read(&self.key_id, "")?)?.to_be_bytes());
            SystemRandom::new()
                .fill(&mut seed)
                .map_err(|_| PrepareError::Random)?;
            key
        } else {
            Zeroizing::new([0; 16])
        };
        Ok(Prepared {
            key: *key,
            iv,
            ping_payload: ping_payload(&seed[..8]),
            id: SESSION_COUNTER
                .fetch_add(1, Ordering::Relaxed)
                .wrapping_add(1),
            control_data: u32::from_ne_bytes(seed[8..].try_into().expect("4 random bytes")),
            width,
            height,
            fps,
            surround_info,
            gamepad_map,
            scale,
            recovery_kbps,
            host_audio,
            rtsp_encrypted,
            sops,
            hdr,
            virtual_display,
        })
    }
}

/// Query strings remain valid through this synchronous call. The caller
/// provides writable storage for the result and erases the copied key.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_launch_prepare(query: &Query, output: *mut Prepared) -> u16 {
    match unsafe { query.prepare() } {
        Ok(mut prepared) => {
            // Keep the stack copy of the session key short-lived.
            unsafe { output.copy_from_nonoverlapping(&prepared, 1) };
            use zeroize::Zeroize;
            prepared.key.zeroize();
            200
        }
        Err(error) => error as u16,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preserves_signed_key_ids_and_milli_fps() {
        assert_eq!(key_id("-2147483648").unwrap(), 0x8000_0000);
        assert_eq!(key_id("4294967295").unwrap(), u32::MAX);
        assert_eq!(key_id("4294967296"), Err(PrepareError::Parameters));
        assert_eq!(mode("2560x1440x59.94"), Some((2560, 1440, 59_940)));
        assert_eq!(mode("1920x1080x0"), Some((1920, 1080, 0)));
        assert_eq!(mode("1920x1080x120000"), Some((1920, 1080, 120_000)));
        assert_eq!(mode("1920x1080xInfinity"), None);
    }

    #[test]
    fn matches_control_and_media_wire_order_and_requires_a_full_key() {
        let key = session_key("00112233445566778899aabbccDDEEFF").unwrap();
        assert_eq!(&key[..4], &[0, 0x11, 0x22, 0x33]);
        assert_eq!(&key[12..], &[0xcc, 0xdd, 0xee, 0xff]);
        assert!(session_key("00112233445566778899aabbccddeeG0").is_err());
        assert!(session_key("001122").is_err());
        assert_eq!(
            ping_payload(&[0, 1, 2, 3, 4, 5, 0xa6, 0xff]),
            *b"FFA6050403020100"
        );
    }
}
