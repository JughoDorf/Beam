use std::{
    ptr,
    sync::{Condvar, Mutex},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use crate::socket::{
    AF_INET, AF_INET6, INVALID_SOCKET, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_STORAGE, SOCKET, sendto,
};

const INTERVAL: Duration = Duration::from_millis(500);
const PAYLOAD_BYTES: usize = 16;
const TARGET_COUNT: usize = 2;

struct Target {
    socket: SOCKET,
    peer: SOCKADDR_STORAGE,
    peer_len: i32,
    bytes: [u8; PAYLOAD_BYTES + 4],
    sequence: u32,
    next: Instant,
}

impl Target {
    fn send(&mut self) {
        let bytes = if self.bytes[0] == 0 {
            b"PING".as_slice()
        } else {
            self.sequence = self.sequence.wrapping_add(1);
            self.bytes[PAYLOAD_BYTES..].copy_from_slice(&self.sequence.to_be_bytes());
            &self.bytes
        };
        // A host can open its UDP listener after our first ping. The receive
        // side handles socket errors and transport startup timeouts.
        unsafe {
            sendto(
                self.socket,
                bytes.as_ptr(),
                bytes.len() as i32,
                0,
                ptr::from_ref(&self.peer).cast(),
                self.peer_len,
            );
        }
        self.next = Instant::now() + INTERVAL;
    }
}

// Start and stop are serialized. The sender holds TARGETS while using a
// borrowed socket, so removing a target makes it safe for C to close it.
static WORKER: Mutex<Option<JoinHandle<()>>> = Mutex::new(None);
static TARGETS: Mutex<[Option<Target>; TARGET_COUNT]> = Mutex::new([const { None }; TARGET_COUNT]);
static WAKE: Condvar = Condvar::new();

fn run() {
    let mut targets = TARGETS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    loop {
        let now = Instant::now();
        let mut next = None::<Instant>;
        for target in targets.iter_mut().flatten() {
            if target.next <= now {
                target.send();
            }
            next = Some(next.map_or(target.next, |deadline| deadline.min(target.next)));
        }
        let Some(next) = next else { return };
        (targets, _) = WAKE
            .wait_timeout(targets, next.saturating_duration_since(Instant::now()))
            .unwrap_or_else(std::sync::PoisonError::into_inner);
    }
}

/// The address is readable for its family-specific length and the socket
/// stays open until the matching stop call returns.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn beam_media_ping_start(
    stream: usize,
    socket: SOCKET,
    remote: *const SOCKADDR_STORAGE,
    remote_len: i32,
    port: u16,
    payload: &[u8; PAYLOAD_BYTES],
) -> i32 {
    if stream >= TARGET_COUNT || socket == INVALID_SOCKET || remote.is_null() || port == 0 {
        return -1;
    }
    let Some(peer) = (unsafe { address_with_port(remote, remote_len, port) }) else {
        return -1;
    };
    let mut bytes = [0; PAYLOAD_BYTES + 4];
    bytes[..PAYLOAD_BYTES].copy_from_slice(payload);

    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let mut targets = TARGETS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if targets[stream].is_some() {
        return -1;
    }
    if worker.is_none() {
        let thread = match thread::Builder::new()
            .name("BeamMediaPing".into())
            .spawn(run)
        {
            Ok(thread) => thread,
            Err(error) => return error.raw_os_error().unwrap_or(-1),
        };
        *worker = Some(thread);
    }
    targets[stream] = Some(Target {
        socket,
        peer,
        peer_len: remote_len,
        bytes,
        sequence: 0,
        next: Instant::now(),
    });
    WAKE.notify_one();
    0
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_media_ping_stop(stream: usize) {
    if stream >= TARGET_COUNT {
        return;
    }
    let mut worker = WORKER
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let mut targets = TARGETS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    targets[stream] = None;
    let empty = targets.iter().all(Option::is_none);
    WAKE.notify_one();
    drop(targets);
    if empty && let Some(thread) = worker.take() {
        let _ = thread.join();
    }
}

/// The address is readable for its family-specific length.
pub(super) unsafe fn address_with_port(
    remote: *const SOCKADDR_STORAGE,
    length: i32,
    port: u16,
) -> Option<SOCKADDR_STORAGE> {
    let mut peer = crate::socket::empty_address();
    let size = match unsafe { (*remote).ss_family } {
        AF_INET => size_of::<SOCKADDR_IN>(),
        AF_INET6 => size_of::<SOCKADDR_IN6>(),
        _ => return None,
    };
    if length != size as i32 {
        return None;
    }
    unsafe {
        ptr::copy_nonoverlapping(remote.cast::<u8>(), (&raw mut peer).cast::<u8>(), size);
        if peer.ss_family == AF_INET {
            (*(&raw mut peer).cast::<SOCKADDR_IN>()).sin_port = port.to_be();
        } else {
            (*(&raw mut peer).cast::<SOCKADDR_IN6>()).sin6_port = port.to_be();
        }
    }
    Some(peer)
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use std::{net::UdpSocket, os::windows::io::AsRawSocket};
    use windows_sys::Win32::Networking::WinSock::getsockname;

    #[test]
    fn sends_both_wire_formats_and_keeps_the_other_stream_alive_after_stop() {
        struct Cleanup;
        impl Drop for Cleanup {
            fn drop(&mut self) {
                beam_media_ping_stop(0);
                beam_media_ping_stop(1);
            }
        }

        let audio = UdpSocket::bind("127.0.0.1:0").unwrap();
        let video = UdpSocket::bind("[::1]:0").unwrap();
        let audio_sender = UdpSocket::bind("127.0.0.1:0").unwrap();
        let video_sender = UdpSocket::bind("[::1]:0").unwrap();
        let _cleanup = Cleanup;
        let payload = [0x4a; PAYLOAD_BYTES];

        for (stream, receiver, sender, token) in [
            (0, &audio, &audio_sender, &[0; PAYLOAD_BYTES]),
            (1, &video, &video_sender, &payload),
        ] {
            receiver
                .set_read_timeout(Some(Duration::from_secs(3)))
                .unwrap();
            let mut address = SOCKADDR_STORAGE::default();
            let mut size = size_of::<SOCKADDR_STORAGE>() as i32;
            let socket = sender.as_raw_socket() as SOCKET;
            assert_eq!(
                unsafe { getsockname(socket, (&raw mut address).cast(), &mut size) },
                0
            );
            assert_eq!(
                unsafe {
                    beam_media_ping_start(
                        stream,
                        socket,
                        &address,
                        size,
                        receiver.local_addr().unwrap().port(),
                        token,
                    )
                },
                0
            );
        }
        let mut bytes = [0; 32];
        let (len, peer) = audio.recv_from(&mut bytes).unwrap();
        assert_eq!(&bytes[..len], b"PING");
        assert_eq!(peer, audio_sender.local_addr().unwrap());
        beam_media_ping_stop(0);
        drop(audio_sender);

        for sequence in [1_u32, 2] {
            let (len, peer) = video.recv_from(&mut bytes).unwrap();
            assert_eq!(len, PAYLOAD_BYTES + 4);
            assert_eq!(peer, video_sender.local_addr().unwrap());
            assert_eq!(bytes[..PAYLOAD_BYTES], payload);
            assert_eq!(bytes[PAYLOAD_BYTES..len], sequence.to_be_bytes());
        }
        beam_media_ping_stop(1);
        assert!(WORKER.lock().unwrap().is_none());
    }
}
