use crate::socket::{OwnedSocket, own, raw_socket};
use crate::{
    Connection,
    audio_reorder::{AUDIO, AudioQueue, MAX_DATAGRAM, RET_IMMEDIATE, RET_READY, RTP_HEADER},
    media_ping, media_receive,
    packet_crypto::AudioReceiver,
    transport,
};
use std::{
    collections::VecDeque,
    ptr,
    sync::{
        Arc, Condvar, Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use crate::socket::{
    INVALID_SOCKET, SOCKADDR_STORAGE, SOCKET, WSAGetLastError,
};

const AUDIO_PING: usize = 0;
const POLL_MS: i32 = 100;
const MAX_PENDING: usize = 30;

#[repr(C)]
struct Ping {
    payload: [u8; 16],
    _sequence: u32,
}

unsafe extern "C" {
    static mut RemoteAddr: SOCKADDR_STORAGE;
    static mut AddrLen: i32;
    static mut AppVersionQuad: [i32; 4];
    static mut AudioPortNumber: u16;
    static mut AudioPingPayload: Ping;
    static mut AudioPacketDuration: i32;
    static mut AudioEncryptionEnabled: bool;
    fn beam_audio_open_socket() -> SOCKET;
    fn beam_audio_setup_renderer() -> i32;
    fn beam_audio_start_renderer();
    fn beam_audio_stop_renderer();
    fn beam_audio_cleanup_renderer();
    fn beam_audio_play_packet(packet: *mut u8, length: i32);
    fn setNonFatalRecvTimeoutMs(socket: SOCKET, timeout_ms: i32) -> i32;
}

struct Buffers {
    pending: VecDeque<(Vec<u8>, Instant)>,
    spare: Vec<Vec<u8>>,
    peak_wait: Duration,
    discarded: u64,
}

struct Channel {
    buffers: Mutex<Buffers>,
    ready: Condvar,
    closed: AtomicBool,
}

impl Channel {
    fn new() -> Self {
        Self {
            buffers: Mutex::new(Buffers {
                pending: VecDeque::with_capacity(MAX_PENDING),
                // Only the decoder can hold a packet outside the queue.
                spare: (0..=MAX_PENDING)
                    .map(|_| Vec::with_capacity(MAX_DATAGRAM))
                    .collect(),
                peak_wait: Duration::ZERO,
                discarded: 0,
            }),
            ready: Condvar::new(),
            closed: AtomicBool::new(false),
        }
    }

    fn push(&self, bytes: &[u8], at: Instant) {
        let mut buffers = self
            .buffers
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if self.closed.load(Ordering::Acquire) {
            return;
        }
        if buffers.pending.len() == MAX_PENDING {
            // Keep playback current if its consumer stopped briefly.
            buffers.discarded += buffers.pending.len() as u64;
            while let Some((old, _)) = buffers.pending.pop_front() {
                buffers.spare.push(old);
            }
        }
        let Some(mut buffer) = buffers.spare.pop() else {
            buffers.discarded = buffers.discarded.saturating_add(1);
            return;
        };
        buffer.clear();
        buffer.extend_from_slice(bytes);
        buffers.pending.push_back((buffer, at));
        self.ready.notify_one();
    }

    fn pop(&self) -> Option<Vec<u8>> {
        let mut buffers = self
            .ready
            .wait_while(
                self.buffers
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner),
                |buffers| buffers.pending.is_empty() && !self.closed.load(Ordering::Acquire),
            )
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if self.closed.load(Ordering::Acquire) {
            return None;
        }
        let (packet, enqueued) = buffers.pending.pop_front()?;
        buffers.peak_wait = buffers.peak_wait.max(enqueued.elapsed());
        Some(packet)
    }

    fn close(&self) {
        let _buffers = self
            .buffers
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        self.closed.store(true, Ordering::Release);
        self.ready.notify_one();
    }
}

struct Playback {
    channel: Arc<Channel>,
    receive: Option<JoinHandle<()>>,
    decode: Option<JoinHandle<()>>,
}

#[derive(Clone, Copy)]
pub(super) struct DeliveryStats {
    pub udp_gap_ms: u32,
    pub decode_wait_ms: u32,
    pub pending_discarded: u64,
}

impl DeliveryStats {
    const EMPTY: Self = Self {
        udp_gap_ms: 0,
        decode_wait_ms: 0,
        pending_discarded: 0,
    };
}

static DELIVERY: Mutex<DeliveryStats> = Mutex::new(DeliveryStats::EMPTY);

#[cfg(feature = "windows-viewer")]
pub(super) fn delivery_stats() -> DeliveryStats {
    *DELIVERY
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
}

fn milliseconds(duration: Duration) -> u32 {
    duration.as_millis().min(u128::from(u32::MAX)) as u32
}

impl Drop for Playback {
    fn drop(&mut self) {
        unsafe { beam_audio_stop_renderer() };
        self.channel.close();
        if let Some(thread) = self.receive.take() {
            let _ = thread.join();
        }
        if let Some(thread) = self.decode.take() {
            let _ = thread.join();
        }
        {
            let buffers = self
                .channel
                .buffers
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            let mut delivery = DELIVERY
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            delivery.decode_wait_ms = milliseconds(buffers.peak_wait);
            delivery.pending_discarded = buffers.discarded;
        }
        unsafe { beam_audio_cleanup_renderer() };
    }
}

struct Stream {
    socket: Option<OwnedSocket>,
    playback: Option<Playback>,
}

static STREAM: Mutex<Stream> = Mutex::new(Stream {
    socket: None,
    playback: None,
});
static RECOVERED: AtomicU32 = AtomicU32::new(0);

pub(super) fn initialize() {
    RECOVERED.store(0, Ordering::Relaxed);
    *DELIVERY
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner) = DeliveryStats::EMPTY;
}

pub(super) fn recovered() -> u32 {
    RECOVERED.load(Ordering::Relaxed)
}

fn socket_error() -> i32 {
    let code = unsafe { WSAGetLastError() };
    if code == 0 { -1 } else { code }
}

// Older NVIDIA hosts wait for audio UDP traffic before acknowledging PLAY.
#[unsafe(no_mangle)]
extern "C" fn notifyAudioPortNegotiationComplete() -> i32 {
    let mut stream = STREAM
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if stream.socket.is_some() {
        return -1;
    }
    let socket = unsafe { beam_audio_open_socket() };
    if socket == INVALID_SOCKET {
        return socket_error();
    }
    let owner = unsafe { own(socket as _) };
    let (length, port, payload) = unsafe { (AddrLen, AudioPortNumber, AudioPingPayload.payload) };
    let result = unsafe {
        media_ping::beam_media_ping_start(
            AUDIO_PING,
            socket,
            &raw const RemoteAddr,
            length,
            port,
            &payload,
        )
    };
    if result == 0 {
        stream.socket = Some(owner);
    }
    result
}

pub(super) extern "C" fn stop() {
    let playback = STREAM
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .playback
        .take();
    drop(playback);
}

pub(super) extern "C" fn destroy() {
    stop();
    let socket = STREAM
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .socket
        .take();
    if let Some(socket) = socket {
        media_ping::beam_media_ping_stop(AUDIO_PING);
        drop(socket);
    }
}

pub(super) fn start(request: &Connection) -> i32 {
    let mut stream = STREAM
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let Some(socket) = stream.socket.as_ref() else {
        return -1;
    };
    let settings = unsafe { (AudioPacketDuration, AudioEncryptionEnabled, AppVersionQuad) };
    if !(1..=60).contains(&settings.0) {
        return -1;
    }
    let cipher = settings.1.then(|| {
        // Both launch values remain live through initialization.
        let (key, id) = unsafe {
            (
                &*request.key.cast::<[u8; 16]>(),
                *request.iv.cast::<[u8; 4]>(),
            )
        };
        AudioReceiver::new(key, u32::from_be_bytes(id))
    });
    match open(
        raw_socket(&socket),
        settings.0 as u32,
        settings.2,
        cipher,
    ) {
        Ok(playback) => {
            stream.playback = Some(playback);
            0
        }
        Err(code) => code,
    }
}

fn open(
    socket: SOCKET,
    duration: u32,
    version: [i32; 4],
    cipher: Option<AudioReceiver>,
) -> Result<Playback, i32> {
    let result = unsafe { beam_audio_setup_renderer() };
    if result != 0 {
        return Err(result);
    }
    let mut playback = Playback {
        channel: Arc::new(Channel::new()),
        receive: None,
        decode: None,
    };
    unsafe { beam_audio_start_renderer() };
    let channel = Arc::clone(&playback.channel);
    playback.decode = Some(
        thread::Builder::new()
            .name("BeamAudioDecode".into())
            .spawn(move || decode(&channel, cipher))
            .map_err(|error| error.raw_os_error().unwrap_or(-1))?,
    );
    let channel = Arc::clone(&playback.channel);
    playback.receive = Some(
        thread::Builder::new()
            .name("BeamAudioRecv".into())
            .spawn(move || {
                let mut reorder = AudioQueue::new(version[..3] < [7, 1, 415][..]);
                let mut peak_gap = Duration::ZERO;
                let result = receive(socket, duration, &channel, &mut reorder, &mut peak_gap);
                RECOVERED.store(reorder.recovered(), Ordering::Relaxed);
                DELIVERY
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .udp_gap_ms = milliseconds(peak_gap);
                if let Err(code) = result
                    && !channel.closed.load(Ordering::Acquire)
                {
                    transport::beam_transport_terminated(code);
                }
            })
            .map_err(|error| error.raw_os_error().unwrap_or(-1))?,
    );
    Ok(playback)
}

fn receive(
    socket: SOCKET,
    duration: u32,
    channel: &Channel,
    reorder: &mut AudioQueue,
    peak_gap: &mut Duration,
) -> Result<(), i32> {
    let use_select = unsafe { setNonFatalRecvTimeoutMs(socket, POLL_MS) } < 0;
    let start = Instant::now();
    let mut buffer = [0; MAX_DATAGRAM];
    let mut ready = [0; MAX_DATAGRAM];
    let mut discard = 500 / duration;
    let mut received = false;
    let mut previous_audio = None;
    let mut receive_failure = media_receive::ReceiveGrace::default();
    while !channel.closed.load(Ordering::Acquire) {
        let length = unsafe {
            media_receive::beam_rust_udp_receive(
                socket,
                buffer.as_mut_ptr(),
                MAX_DATAGRAM as i32,
                use_select,
                POLL_MS,
            )
        };
        match length {
            media_receive::OVERSIZED_DATAGRAM => continue,
            code if code < 0 => {
                receive_failure.retry(socket_error())?;
                continue;
            }
            0 if received => discard = 0,
            _ => {}
        }
        receive_failure.check()?;
        if length < RTP_HEADER as i32 {
            continue;
        }
        receive_failure.received();
        received = true;
        if discard != 0 {
            if buffer[1] == AUDIO {
                discard -= 1;
            }
            continue;
        }
        let now = Instant::now();
        if buffer[1] == AUDIO
            && let Some(previous) = previous_audio.replace(now)
        {
            *peak_gap = (*peak_gap).max(now - previous);
        }
        let packet = &mut buffer[..length as usize];
        packet[2..4].reverse();
        packet[4..8].reverse();
        packet[8..12].reverse();
        match reorder.add(packet, duration, (now - start).as_micros() as u64) {
            RET_IMMEDIATE => channel.push(packet, now),
            RET_READY => {
                while let Some(length) = reorder.pop(&mut ready) {
                    channel.push(&ready[..length], now);
                }
            }
            _ => {}
        }
    }
    Ok(())
}

fn decode(channel: &Channel, cipher: Option<AudioReceiver>) {
    while let Some(mut packet) = channel.pop() {
        if packet.is_empty() {
            // A missing-packet placeholder requests Opus loss concealment.
            unsafe { beam_audio_play_packet(ptr::null_mut(), 0) };
        } else {
            let sequence = u16::from_ne_bytes([packet[2], packet[3]]);
            let payload = &mut packet[RTP_HEADER..];
            let length = match &cipher {
                Some(cipher) => cipher.open(sequence, payload),
                None => Some(payload.len()),
            };
            if let Some(length) = length {
                unsafe { beam_audio_play_packet(payload.as_mut_ptr(), length as i32) };
            }
        }
        channel
            .buffers
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .spare
            .push(packet);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_full_playback_queue_keeps_the_new_packet_and_recycles_old_buffers() {
        let channel = Channel::new();
        let now = Instant::now();
        channel.push(b"in flight", now);
        let in_flight = channel.pop().unwrap();
        for index in 0..MAX_PENDING {
            channel.push(&[index as u8], now);
        }
        channel.push(b"recent", now);
        assert_eq!(channel.pop().unwrap(), b"recent");
        assert_eq!(in_flight, b"in flight");
        assert_eq!(
            channel
                .buffers
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .spare
                .len(),
            MAX_PENDING - 1
        );
        assert_eq!(
            channel
                .buffers
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner)
                .discarded,
            MAX_PENDING as u64
        );
        channel.close();
        assert!(channel.pop().is_none());
    }
}
