use crate::media_handshake::{MediaHandshake, MediaPeer};
use socket2::{Domain, Protocol, Socket, Type};
use std::{
    cell::UnsafeCell,
    io,
    net::{Ipv4Addr, Ipv6Addr, SocketAddr, UdpSocket},
    os::windows::io::{AsRawHandle, AsRawSocket, FromRawHandle, OwnedHandle},
    ptr::{self, addr_of_mut},
    slice,
    sync::{Arc, Mutex},
    thread::{self, JoinHandle},
};
use windows_sys::Win32::{
    Foundation::{HANDLE, WAIT_FAILED, WAIT_OBJECT_0},
    Networking::WinSock::{
        AF_INET, AF_INET6, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_INET, SOCKET, WSA_IO_INCOMPLETE,
        WSA_IO_PENDING, WSABUF, WSAECONNREFUSED, WSAECONNRESET, WSAEINVAL, WSAEMSGSIZE,
        WSAGetLastError, WSAGetOverlappedResult, WSARecvFrom,
    },
    System::{
        IO::{CancelIoEx, OVERLAPPED},
        Threading::{
            CreateEventW, INFINITE, ResetEvent, SetEvent, WaitForMultipleObjects,
            WaitForSingleObject,
        },
    },
};

const VIDEO: usize = 0;
const AUDIO: usize = 1;
const PING_PAYLOAD: usize = 16;
const PING_MESSAGE: usize = PING_PAYLOAD + size_of::<u32>();
const RECEIVE_BYTES: usize = 2048;
const VIDEO_SEND_BUFFER: usize = 1024 * 1024;

type Log = extern "C" fn(u8, i32);

#[derive(PartialEq, Eq)]
enum PeerAddress {
    V4([u8; 4]),
    V6([u8; 16], u32),
}

impl From<MediaPeer> for PeerAddress {
    fn from(peer: MediaPeer) -> Self {
        if peer.ipv6 == 0 {
            return Self::V4(peer.address[..4].try_into().unwrap());
        }
        if let Some(mapped) = Ipv6Addr::from(peer.address).to_ipv4_mapped() {
            return Self::V4(mapped.octets());
        }
        Self::V6(peer.address, peer.scope_id)
    }
}

struct Route {
    token: Option<[u8; PING_PAYLOAD]>,
    legacy_address: Option<PeerAddress>,
    tracks: [Option<Arc<MediaHandshake>>; 2],
}

#[derive(Default)]
struct Routes(Mutex<Vec<Route>>);

impl Routes {
    fn add(&self, route: Route) {
        self.0.lock().unwrap().push(route);
    }

    fn remove(&self, video: bool, handshake: *const MediaHandshake) {
        let track = if video { VIDEO } else { AUDIO };
        self.0.lock().unwrap().retain_mut(|route| {
            if route.tracks[track]
                .as_ref()
                .is_some_and(|current| Arc::as_ptr(current) == handshake)
            {
                route.tracks[track] = None;
            }
            route.tracks.iter().any(Option::is_some)
        });
    }

    fn receive(&self, track: usize, peer: MediaPeer, bytes: &[u8]) {
        let address = (bytes == b"PING").then(|| PeerAddress::from(peer));
        let token = (bytes.len() >= PING_MESSAGE).then(|| &bytes[..PING_PAYLOAD]);
        if address.is_none() && token.is_none() {
            return;
        }
        let routes = self.0.lock().unwrap();
        let handshake = routes.iter().find_map(|route| {
            let matches = match token {
                Some(token) => route
                    .token
                    .as_ref()
                    .is_some_and(|expected| expected == token),
                None => address == route.legacy_address,
            };
            if matches {
                route.tracks[track].as_ref()
            } else {
                None
            }
        });
        if let Some(handshake) = handshake {
            handshake.offer(peer);
        }
    }
}

fn bind(ipv6: bool, port: u16) -> io::Result<Socket> {
    let address = if ipv6 {
        SocketAddr::new(Ipv6Addr::UNSPECIFIED.into(), port)
    } else {
        SocketAddr::new(Ipv4Addr::UNSPECIFIED.into(), port)
    };
    let socket = Socket::new(
        Domain::for_address(address),
        Type::DGRAM,
        Some(Protocol::UDP),
    )?;
    if ipv6 {
        socket.set_only_v6(false)?;
    }
    socket.bind(&address.into())?;
    Ok(socket)
}

fn event() -> io::Result<OwnedHandle> {
    let handle = unsafe { CreateEventW(ptr::null(), 1, 0, ptr::null()) };
    if handle.is_null() {
        Err(io::Error::last_os_error())
    } else {
        Ok(unsafe { OwnedHandle::from_raw_handle(handle) })
    }
}

struct ReceiveBuffer {
    overlapped: OVERLAPPED,
    address: SOCKADDR_INET,
    address_len: i32,
    flags: u32,
    data: [u8; RECEIVE_BYTES],
}

impl ReceiveBuffer {
    fn peer(&self) -> Option<MediaPeer> {
        match unsafe { self.address.si_family } {
            AF_INET if self.address_len >= size_of::<SOCKADDR_IN>() as i32 => {
                let address = unsafe { self.address.Ipv4 };
                let mut bytes = [0; 16];
                bytes[..4].copy_from_slice(&unsafe { address.sin_addr.S_un.S_addr }.to_ne_bytes());
                Some(MediaPeer {
                    address: bytes,
                    scope_id: 0,
                    port: u16::from_be(address.sin_port),
                    ipv6: 0,
                })
            }
            AF_INET6 if self.address_len >= size_of::<SOCKADDR_IN6>() as i32 => {
                let address = unsafe { self.address.Ipv6 };
                Some(MediaPeer {
                    address: unsafe { address.sin6_addr.u.Byte },
                    scope_id: unsafe { address.Anonymous.sin6_scope_id },
                    port: u16::from_be(address.sin6_port),
                    ipv6: 1,
                })
            }
            _ => None,
        }
    }
}

struct Receive {
    socket: SOCKET,
    pending: bool,
    storage: Box<UnsafeCell<ReceiveBuffer>>,
    ready: OwnedHandle,
}

fn ignored_receive_error(error: i32) -> bool {
    matches!(error, WSAECONNREFUSED | WSAECONNRESET | WSAEMSGSIZE)
}

impl Receive {
    fn new(socket: &UdpSocket, ready: OwnedHandle) -> Self {
        Self {
            socket: socket.as_raw_socket() as SOCKET,
            pending: false,
            storage: Box::new(UnsafeCell::new(ReceiveBuffer {
                overlapped: OVERLAPPED::default(),
                address: SOCKADDR_INET::default(),
                address_len: 0,
                flags: 0,
                data: [0; RECEIVE_BYTES],
            })),
            ready,
        }
    }

    fn post(&mut self) -> Result<(), i32> {
        if self.pending {
            return Ok(());
        }
        // Winsock retains these field addresses until completion. The allocation
        // stays fixed and Rust does not reference its contents while I/O is pending.
        let storage = self.storage.get();
        let ready = self.ready.as_raw_handle();
        let result = unsafe {
            if ResetEvent(ready) == 0 {
                return Err(io::Error::last_os_error()
                    .raw_os_error()
                    .unwrap_or(WSAEINVAL));
            }
            (*storage).overlapped = OVERLAPPED {
                hEvent: ready,
                ..OVERLAPPED::default()
            };
            (*storage).address_len = size_of::<SOCKADDR_INET>() as i32;
            (*storage).flags = 0;
            let buffer = WSABUF {
                len: RECEIVE_BYTES as u32,
                buf: addr_of_mut!((*storage).data).cast(),
            };
            WSARecvFrom(
                self.socket,
                &buffer,
                1,
                ptr::null_mut(),
                addr_of_mut!((*storage).flags),
                addr_of_mut!((*storage).address).cast(),
                addr_of_mut!((*storage).address_len),
                addr_of_mut!((*storage).overlapped),
                None,
            )
        };
        if result != 0 {
            let error = unsafe { WSAGetLastError() };
            if ignored_receive_error(error) {
                return Ok(());
            }
            if error != WSA_IO_PENDING {
                return Err(error);
            }
        }
        self.pending = true;
        Ok(())
    }

    fn complete(&mut self) -> Result<Option<(MediaPeer, &[u8])>, i32> {
        let storage = self.storage.get();
        let mut bytes = 0;
        let mut flags = 0;
        if unsafe {
            WSAGetOverlappedResult(
                self.socket,
                addr_of_mut!((*storage).overlapped),
                &mut bytes,
                0,
                &mut flags,
            )
        } == 0
        {
            let error = unsafe { WSAGetLastError() };
            if error != WSA_IO_INCOMPLETE {
                self.pending = false;
            }
            return if ignored_receive_error(error) {
                Ok(None)
            } else {
                Err(error)
            };
        }
        self.pending = false;
        let buffer = unsafe { &*storage };
        Ok(buffer.peer().zip(buffer.data.get(..bytes as usize)))
    }
}

impl Drop for Receive {
    fn drop(&mut self) {
        if self.pending {
            let mut bytes = 0;
            let mut flags = 0;
            let overlap = unsafe { addr_of_mut!((*self.storage.get()).overlapped) };
            // Cancellation can race a datagram. Wait for either completion
            // before freeing the address, data and OVERLAPPED fields.
            unsafe {
                CancelIoEx(self.socket as HANDLE, overlap);
                WSAGetOverlappedResult(self.socket, overlap, &mut bytes, 1, &mut flags);
            }
        }
    }
}

struct Shared {
    sockets: [UdpSocket; 2],
    stop: OwnedHandle,
    routes: Routes,
}

impl Shared {
    fn receive(&self, events: [OwnedHandle; 2]) -> Result<(), (u8, i32)> {
        let [video, audio] = events;
        let mut tracks = [
            Receive::new(&self.sockets[VIDEO], video),
            Receive::new(&self.sockets[AUDIO], audio),
        ];
        let events = [
            self.stop.as_raw_handle(),
            tracks[VIDEO].ready.as_raw_handle(),
            tracks[AUDIO].ready.as_raw_handle(),
        ];
        loop {
            for (index, track) in tracks.iter_mut().enumerate() {
                track.post().map_err(|error| (3 + index as u8, error))?;
            }
            // A truncated datagram or ICMP error can be consumed synchronously.
            // Retry that socket while giving the other track its own opportunity.
            let timeout = if tracks.iter().all(|track| track.pending) {
                INFINITE
            } else {
                0
            };
            let result =
                unsafe { WaitForMultipleObjects(events.len() as u32, events.as_ptr(), 0, timeout) };
            if result == WAIT_OBJECT_0 {
                return Ok(());
            }
            if result == WAIT_FAILED {
                return Err((
                    2,
                    io::Error::last_os_error()
                        .raw_os_error()
                        .unwrap_or(WSAEINVAL),
                ));
            }
            for (index, track) in tracks.iter_mut().enumerate() {
                if track.pending
                    && unsafe { WaitForSingleObject(events[1 + index], 0) } == WAIT_OBJECT_0
                {
                    if let Some((peer, bytes)) =
                        track.complete().map_err(|error| (3 + index as u8, error))?
                    {
                        self.routes.receive(index, peer, bytes);
                    }
                }
            }
        }
    }
}

struct MediaIo {
    shared: Arc<Shared>,
    worker: Option<JoinHandle<()>>,
}

impl MediaIo {
    fn open(
        ipv6: bool,
        video_port: u16,
        audio_port: u16,
        log: Log,
    ) -> Result<Self, (u8, io::Error)> {
        let video = bind(ipv6, video_port).map_err(|error| (0, error))?;
        if let Err(error) = video.set_send_buffer_size(VIDEO_SEND_BUFFER) {
            log(5, error.raw_os_error().unwrap_or(WSAEINVAL));
        }
        let audio = bind(ipv6, audio_port).map_err(|error| (1, error))?;
        let events = [
            event().map_err(|error| (2, error))?,
            event().map_err(|error| (2, error))?,
        ];
        let shared = Arc::new(Shared {
            sockets: [video.into(), audio.into()],
            stop: event().map_err(|error| (2, error))?,
            routes: Routes::default(),
        });
        let receiver = Arc::clone(&shared);
        let worker = thread::Builder::new()
            .name("beam-media-recv".into())
            .spawn(move || {
                if let Err((operation, error)) = receiver.receive(events) {
                    log(operation, error);
                }
            })
            .map_err(|error| (2, error))?;
        Ok(Self {
            shared,
            worker: Some(worker),
        })
    }

    fn stop(&mut self) {
        if let Some(worker) = self.worker.take() {
            unsafe { SetEvent(self.shared.stop.as_raw_handle()) };
            let _ = worker.join();
        }
    }
}

impl Drop for MediaIo {
    fn drop(&mut self) {
        self.stop();
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_io_open(
    ipv6: bool,
    video_port: u16,
    audio_port: u16,
    log: Log,
) -> *mut MediaIo {
    match MediaIo::open(ipv6, video_port, audio_port, log) {
        Ok(media) => Box::into_raw(Box::new(media)),
        Err((operation, error)) => {
            log(operation, error.raw_os_error().unwrap_or(WSAEINVAL));
            ptr::null_mut()
        }
    }
}

/// # Safety
/// The handle is live and all users of its sockets and routes have finished.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_media_io_free(media: *mut MediaIo) {
    drop(unsafe { Box::from_raw(media) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_io_stop(media: &mut MediaIo) {
    media.stop();
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_io_socket(media: &MediaIo, video: bool) -> SOCKET {
    media.shared.sockets[if video { VIDEO } else { AUDIO }].as_raw_socket() as SOCKET
}

/// # Safety
/// Each handshake is a live owning handle from beam_media_handshake_create.
/// Nonempty payload and nonnull address remain valid for this call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_media_io_add(
    media: &MediaIo,
    token: *const u8,
    len: usize,
    legacy_address: *const MediaPeer,
    video: *const MediaHandshake,
    audio: *const MediaHandshake,
) {
    let token = if len == PING_PAYLOAD && !token.is_null() {
        unsafe { slice::from_raw_parts(token, len) }.try_into().ok()
    } else {
        None
    };
    let legacy_address = unsafe { legacy_address.as_ref() }
        .copied()
        .map(PeerAddress::from);
    let tracks = [video, audio].map(|handle| unsafe {
        Arc::increment_strong_count(handle);
        Some(Arc::from_raw(handle))
    });
    media.shared.routes.add(Route {
        token,
        legacy_address,
        tracks,
    });
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_io_remove(media: &MediaIo, video: bool, handshake: *const MediaHandshake) {
    media.shared.routes.remove(video, handshake);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    const WAIT: Duration = Duration::from_secs(2);
    extern "C" fn ignore_log(_: u8, _: i32) {}

    #[test]
    fn receives_token_and_legacy_pings_on_separate_tracks() {
        let media = MediaIo::open(true, 0, 0, ignore_log).unwrap();
        let ports = media
            .shared
            .sockets
            .each_ref()
            .map(|socket| socket.local_addr().unwrap().port());
        let video = Arc::new(MediaHandshake::default());
        let audio = Arc::new(MediaHandshake::default());
        let payload = *b"0123456789ABCDEF";
        media.shared.routes.add(Route {
            token: Some(payload),
            legacy_address: Some(PeerAddress::V4(Ipv4Addr::LOCALHOST.octets())),
            tracks: [Some(Arc::clone(&video)), Some(Arc::clone(&audio))],
        });
        let client = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let sender_port = client.local_addr().unwrap().port();
        let video_address = (Ipv4Addr::LOCALHOST, ports[VIDEO]);
        client
            .send_to(&[0; RECEIVE_BYTES + 1], video_address)
            .unwrap();
        client.send_to(&[0; PING_MESSAGE], video_address).unwrap();
        client.send_to(&payload, video_address).unwrap();
        let mut ping = [0; PING_MESSAGE];
        ping[..PING_PAYLOAD].copy_from_slice(&payload);
        client.send_to(&ping, video_address).unwrap();
        let peer = video.wait(WAIT).unwrap();
        assert_eq!(peer.port, sender_port);
        assert!(PeerAddress::from(peer) == PeerAddress::V4(Ipv4Addr::LOCALHOST.octets()));
        media.shared.routes.remove(true, Arc::as_ptr(&video));
        client
            .send_to(b"PING", (Ipv4Addr::LOCALHOST, ports[AUDIO]))
            .unwrap();
        assert_eq!(audio.wait(WAIT).unwrap().port, sender_port);
        media.shared.routes.remove(false, Arc::as_ptr(&audio));
        assert!(media.shared.routes.0.lock().unwrap().is_empty());

        let video = Arc::new(MediaHandshake::default());
        media.shared.routes.add(Route {
            token: Some(payload),
            legacy_address: None,
            tracks: [Some(Arc::clone(&video)), None],
        });
        let client = UdpSocket::bind((Ipv6Addr::LOCALHOST, 0)).unwrap();
        client
            .send_to(&ping, (Ipv6Addr::LOCALHOST, ports[VIDEO]))
            .unwrap();
        let peer = video.wait(WAIT).unwrap();
        assert_eq!(peer.address, Ipv6Addr::LOCALHOST.octets());
        assert_eq!(peer.port, client.local_addr().unwrap().port());
        drop(media);
        let sockets = ports.map(|port| bind(true, port).unwrap());
        drop(sockets);
    }

    #[test]
    fn releases_video_port_if_audio_bind_fails() {
        let busy = bind(false, 0).unwrap();
        let audio = busy.local_addr().unwrap().as_socket().unwrap().port();
        let available = bind(false, 0).unwrap();
        let video = available.local_addr().unwrap().as_socket().unwrap().port();
        drop(available);
        let result = MediaIo::open(false, video, audio, ignore_log);
        assert!(matches!(result, Err((1, _))));
        let _rebound = bind(false, video).unwrap();
    }
}
