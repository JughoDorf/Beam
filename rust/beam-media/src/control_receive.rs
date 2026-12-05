use crate::{
    Connection, control_feedback, control_recovery, control_v2, media_receive::ReceiveGrace,
    transport,
};
use openssl::{cipher::Cipher, cipher_ctx::CipherCtx};
use ring::aead::{AES_128_GCM, LessSafeKey, UnboundKey};
use std::{
    ffi::c_void,
    ptr, slice,
    sync::{
        Mutex,
        atomic::{AtomicBool, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use crate::socket::{WSAEINTR, WSAETIMEDOUT};

const HDR_FIELDS: usize = 13;
const TERMINATION: usize = 7;
const HDR: usize = 8;
const FEEDBACK: [usize; 6] = [6, HDR, 9, 10, 11, 12];
const KEYSIZE: usize = 16;
const MAX_WAIT: u32 = 100;
const CONNECT_TIMEOUT: Duration = Duration::from_secs(10);
const MAX_PACKET: usize = u16::MAX as usize + 4;

#[repr(C)]
struct Config {
    types: [u16; 13],
    enet: bool,
    encrypted: bool,
    control_v2: bool,
    sunshine: bool,
}

impl Config {
    fn matches(&self, index: usize, kind: u16) -> bool {
        self.types[index] != u16::MAX && self.types[index] == kind
    }
}

#[repr(C)]
struct Poll {
    packet: *mut c_void,
    data: *const u8,
    length: usize,
    wait_ms: u32,
    error: i32,
    draining: bool,
    intercepted: bool,
}

unsafe extern "C" {
    fn beam_control_uses_enet() -> bool;
    fn beam_control_enet_port() -> u16;
    fn beam_control_open(use_enet: bool) -> i32;
    fn beam_control_connect_poll(timeout_ms: u32, socket_error: *mut i32) -> i32;
    fn beam_control_confirm_peer();
    fn beam_control_send_start(second: bool) -> i32;
    fn beam_control_abort_open(confirmed: bool);
    fn beam_control_receive_config() -> Config;
    fn beam_control_poll(poll: *mut Poll);
    fn beam_control_wait(timeout_ms: u32);
    fn beam_control_end_drain();
    fn beam_control_drop_peer();
    fn beam_control_release_packet(packet: *mut c_void);
    fn beam_control_recent_rtt(rtt: *mut u32, variance: *mut u32, max_age_ms: u32) -> bool;
}

// The caller holds the transport state lock while the ENet host is live.
pub(super) fn recent_rtt() -> Option<(u32, u32)> {
    let (mut rtt, mut variance) = (0, 0);
    unsafe { beam_control_recent_rtt(&mut rtt, &mut variance, 2_000) }.then_some((rtt, variance))
}

fn wait_for_enet() -> Result<(), i32> {
    let deadline = Instant::now() + CONNECT_TIMEOUT;
    loop {
        if transport::beam_connection_interrupted() {
            return Err(WSAEINTR);
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(WSAETIMEDOUT);
        }
        let mut socket_error = 0;
        let event = unsafe {
            beam_control_connect_poll(
                remaining.as_millis().clamp(1, u128::from(MAX_WAIT)) as u32,
                &mut socket_error,
            )
        };
        match event {
            0 => continue,
            1 => return Ok(()),
            _ => {
                return Err(if socket_error != 0 {
                    socket_error
                } else {
                    event
                });
            }
        }
    }
}

pub(super) fn open() -> i32 {
    let enet = unsafe { beam_control_uses_enet() };
    let error = unsafe { beam_control_open(enet) };
    if error != 0 {
        return error;
    }
    if enet {
        if let Err(error) = wait_for_enet() {
            let port = unsafe { beam_control_enet_port() };
            eprintln!("Failed to establish ENet connection on UDP port {port}: error {error}");
            unsafe { beam_control_abort_open(false) };
            return error;
        }
        unsafe { beam_control_confirm_peer() };
    }
    for second in [false, true] {
        let error = unsafe { beam_control_send_start(second) };
        if error != 0 {
            unsafe { beam_control_abort_open(true) };
            return error;
        }
    }
    0
}

impl Poll {
    fn get() -> Self {
        let mut result = std::mem::MaybeUninit::uninit();
        unsafe {
            beam_control_poll(result.as_mut_ptr());
            result.assume_init()
        }
    }

    fn bytes(&self) -> &[u8] {
        if self.data.is_null() || self.length == 0 {
            return &[];
        }
        unsafe { slice::from_raw_parts(self.data, self.length) }
    }
}

impl Drop for Poll {
    fn drop(&mut self) {
        if !self.packet.is_null() {
            unsafe { beam_control_release_packet(self.packet) }
        }
    }
}

enum Crypto {
    Plain,
    V2(LessSafeKey),
    Legacy(CipherCtx),
}

fn legacy(key: &[u8; KEYSIZE]) -> Result<CipherCtx, i32> {
    let mut ctx = CipherCtx::new().map_err(|_| -1)?;
    ctx.decrypt_init(Some(Cipher::aes_128_gcm()), None, None)
        .map_err(|_| -1)?;
    ctx.set_iv_length(16).map_err(|_| -1)?;
    ctx.decrypt_init(None, Some(key), None).map_err(|_| -1)?;
    Ok(ctx)
}

fn open_legacy(ctx: &mut CipherCtx, outer: &[u8], buffer: &mut [u8]) -> Option<usize> {
    let size = usize::from(u16::from_le_bytes(outer[2..4].try_into().ok()?));
    let outer = outer.get(..size + 4)?;
    let encrypted = outer.get(control_v2::PREFIX..)?;
    if encrypted.len() < control_v2::INNER_HEADER {
        return None;
    }
    let mut iv = [0; 16];
    iv[0] = outer[4];
    ctx.decrypt_init(None, None, Some(&iv)).ok()?;
    ctx.set_tag(&outer[control_v2::HEADER..control_v2::PREFIX])
        .ok()?;
    let used = ctx.cipher_update(encrypted, Some(buffer)).ok()?;
    Some(used + ctx.cipher_final(&mut buffer[used..]).ok()?)
}

struct Receiver {
    crypto: Crypto,
    buffer: Vec<u8>,
}

impl Receiver {
    fn new(config: &Config, request: &Connection) -> Result<Self, i32> {
        let crypto = if config.encrypted {
            // The key is borrowed only while constructing the cipher.
            let key = unsafe { &*request.key.cast::<[u8; KEYSIZE]>() };
            if config.control_v2 {
                Crypto::V2(LessSafeKey::new(
                    UnboundKey::new(&AES_128_GCM, key).map_err(|_| -1)?,
                ))
            } else {
                Crypto::Legacy(legacy(key)?)
            }
        } else {
            Crypto::Plain
        };
        Ok(Self {
            crypto,
            buffer: Vec::new(),
        })
    }

    fn open<'a>(&'a mut self, packet: &'a [u8]) -> Option<(u16, &'a [u8])> {
        let outer = u16::from_le_bytes(*packet.first_chunk()?);
        if matches!(self.crypto, Crypto::Plain) {
            return Some((outer, &packet[2..]));
        }
        if outer != 1
            || !(control_v2::PREFIX + control_v2::INNER_HEADER..=MAX_PACKET).contains(&packet.len())
        {
            return None;
        }
        self.buffer.resize(packet.len(), 0);
        let used = match &mut self.crypto {
            Crypto::Plain => unreachable!(),
            Crypto::V2(key) => {
                control_v2::open_after_type(key, b'H', &packet[2..], &mut self.buffer)?
            }
            Crypto::Legacy(ctx) => open_legacy(ctx, packet, &mut self.buffer)?,
        };
        let plain = self.buffer.get(..used)?;
        let kind = u16::from_le_bytes(*plain.first_chunk()?);
        Some((kind, plain.get(control_v2::INNER_HEADER..)?))
    }
}

#[derive(Clone, Copy, Default)]
struct HdrState {
    enabled: bool,
    metadata: Option<[u16; HDR_FIELDS]>,
}

impl HdrState {
    fn from_wire(bytes: &[u8], sunshine: bool) -> Option<Self> {
        let (&enabled, data) = bytes.split_first()?;
        let enabled = enabled != 0;
        let metadata = (enabled && sunshine).then(|| {
            let mut fields = [0; HDR_FIELDS];
            for (field, value) in fields.iter_mut().zip(data.chunks_exact(2)) {
                *field = u16::from_le_bytes(value.try_into().unwrap());
            }
            fields
        });
        Some(Self { enabled, metadata })
    }
}

static DISPLAY: Mutex<HdrState> = Mutex::new(HdrState {
    enabled: false,
    metadata: None,
});
static WORKER: Mutex<Option<JoinHandle<()>>> = Mutex::new(None);
static STOP: AtomicBool = AtomicBool::new(true);

pub(super) fn reset() {
    *DISPLAY
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = HdrState::default();
}

#[unsafe(no_mangle)]
extern "C" fn LiGetCurrentHostDisplayHdrMode() -> bool {
    DISPLAY
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .enabled
}

/// A non-null output points to writable SS_HDR_METADATA storage.
#[unsafe(no_mangle)]
unsafe extern "C" fn LiGetHdrMetadata(metadata: *mut [u16; HDR_FIELDS]) -> bool {
    if !metadata.is_null()
        && let Some(fields) = DISPLAY
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .metadata
    {
        unsafe { ptr::write_unaligned(metadata, fields) };
        return true;
    }
    false
}

fn termination(bytes: &[u8], have_video: bool) -> Option<i32> {
    let closed = if have_video { 0 } else { -102 };
    if let Some(fields) = bytes.first_chunk::<4>() {
        Some(match u32::from_be_bytes(*fields) {
            0x800e9403 => -104,
            0x800e9302 => -103,
            0x80030023 => closed,
            code => code as i32,
        })
    } else {
        let reason = u16::from_le_bytes(*bytes.first_chunk()?);
        Some(if reason == 0x0100 {
            closed
        } else {
            i32::from(reason)
        })
    }
}

fn dispatch(config: &Config, kind: u16, payload: &[u8]) -> Option<i32> {
    if config.matches(HDR, kind) {
        *DISPLAY
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) =
            HdrState::from_wire(payload, config.sunshine)?;
    }
    if let Some(index) = FEEDBACK
        .into_iter()
        .find(|&index| config.matches(index, kind))
    {
        control_feedback::enqueue(index as i32, payload);
    } else if config.matches(TERMINATION, kind) {
        return termination(payload, control_recovery::beam_recovery_has_video());
    }
    None
}

fn run(config: Config, mut receiver: Receiver) -> Result<(), i32> {
    let mut drain_deadline = None;
    let mut route = ReceiveGrace::default();
    while !STOP.load(Ordering::Acquire) && !transport::beam_connection_interrupted() {
        let poll = Poll::get();
        if poll.error != 0 {
            route.retry(poll.error)?;
            continue;
        }
        if !poll.packet.is_null() {
            route.received();
            drain_deadline = None;
            if let Some((kind, payload)) = receiver.open(poll.bytes())
                && let Some(code) = dispatch(&config, kind, payload)
            {
                // Publish the host's reason before other workers observe the
                // closed peer and can report a secondary transport error.
                transport::beam_transport_terminated(code);
                // The host has already ended the session, so an ENet
                // disconnect request from us would never be acknowledged.
                unsafe { beam_control_drop_peer() };
                return Ok(());
            }
            continue;
        }
        route.check()?;
        let wait = if poll.draining {
            let now = Instant::now();
            let end = *drain_deadline.get_or_insert_with(|| {
                now + Duration::from_millis(if poll.intercepted { 100 } else { 1_000 })
            });
            if now >= end {
                if !poll.intercepted {
                    return Err(-105);
                }
                unsafe { beam_control_end_drain() };
                drain_deadline = None;
                continue;
            }
            ((end - now).as_millis() as u32).clamp(1, MAX_WAIT)
        } else {
            poll.wait_ms.min(MAX_WAIT)
        };
        unsafe { beam_control_wait(wait) };
    }
    Ok(())
}

pub(super) fn start(request: &Connection) -> i32 {
    let config = unsafe { beam_control_receive_config() };
    if !config.enet {
        return 0;
    }
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if worker.is_some() {
        return -1;
    }
    let receiver = match Receiver::new(&config, request) {
        Ok(receiver) => receiver,
        Err(code) => return code,
    };
    STOP.store(false, Ordering::Release);
    match thread::Builder::new()
        .name("BeamControlRecv".into())
        .spawn(move || {
            if let Err(code) = run(config, receiver)
                && !STOP.load(Ordering::Acquire)
                && !transport::beam_connection_interrupted()
            {
                transport::beam_transport_terminated(code);
            }
        }) {
        Ok(thread) => {
            *worker = Some(thread);
            0
        }
        Err(error) => {
            STOP.store(true, Ordering::Release);
            error.raw_os_error().unwrap_or(-1)
        }
    }
}

pub(super) fn stop() {
    STOP.store(true, Ordering::Release);
    if let Some(worker) = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .take()
    {
        let _ = worker.join();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn termination_keeps_legacy_and_extended_codes_and_ignores_truncated_messages() {
        assert_eq!(termination(&[0], false), None);
        assert_eq!(termination(&[0, 1], false), Some(-102));
        assert_eq!(termination(&[0, 1], true), Some(0));
        assert_eq!(termination(&[0x80, 0x03, 0, 0x23], false), Some(-102));
        assert_eq!(termination(&[0x80, 0x0e, 0x94, 3], true), Some(-104));
        assert_eq!(termination(&[0x80, 0x0e, 0x93, 2], true), Some(-103));
    }

    #[test]
    fn hdr_metadata_from_older_hosts_zero_fills_missing_fields() {
        assert!(HdrState::from_wire(&[], true).is_none());
        let state = HdrState::from_wire(&[1, 0x34, 0x12, 0xff], true).unwrap();
        assert!(state.enabled);
        let fields = state.metadata.unwrap();
        assert_eq!(&fields[..2], &[0x1234, 0]);
        assert!(fields[1..].iter().all(|&value| value == 0));
        assert!(HdrState::from_wire(&[1], false).unwrap().metadata.is_none());
    }

    #[test]
    fn legacy_receive_authenticates_the_padded_iv_and_reuses_the_context_after_failure() {
        use openssl::symm::{Cipher, encrypt_aead};

        let key = [0x3e; KEYSIZE];
        let plain = [0x0b, 1, 2, 0, 80, 90];
        let mut tag = [0; 16];
        let mut iv = [0; 16];
        iv[0] = 123;
        let encrypted = encrypt_aead(
            Cipher::aes_128_gcm(),
            &key,
            Some(&iv),
            &[],
            &plain,
            &mut tag,
        )
        .unwrap();
        let mut packet = vec![1, 0, (20 + encrypted.len()) as u8, 0, 123, 7, 6, 4];
        packet.extend_from_slice(&tag);
        packet.extend_from_slice(&encrypted);
        let mut receiver = Receiver {
            crypto: Crypto::Legacy(legacy(&key).unwrap()),
            buffer: Vec::new(),
        };
        assert_eq!(receiver.open(&packet), Some((0x010b, &[80, 90][..])));
        packet[8] ^= 1;
        assert_eq!(receiver.open(&packet), None);
        packet[8] ^= 1;
        assert_eq!(receiver.open(&packet), Some((0x010b, &[80, 90][..])));
    }
}
