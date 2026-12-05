use crate::socket::{OwnedSocket, own, disown};
use std::{
    ptr, thread,
    time::{Duration, Instant},
};
use crate::socket::{
    AF_INET, AF_INET6, FD_SET, INVALID_SOCKET, IPPROTO_UDP, SO_RCVBUF,
    SOCK_DGRAM, SOCKADDR, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_STORAGE, SOCKET, SOL_SOCKET, TIMEVAL,
    WSA_IO_PENDING, WSAEAFNOSUPPORT, WSAECONNRESET, WSAEHOSTDOWN, WSAEHOSTUNREACH, WSAEINTR,
    WSAEINVAL, WSAEMSGSIZE, WSAENETDOWN, WSAENETRESET, WSAENETUNREACH, WSAETIMEDOUT,
    WSAEWOULDBLOCK, WSAGetLastError, WSASetLastError, bind, recvfrom, select, setsockopt,
    socket,
};

pub(super) const OVERSIZED_DATAGRAM: i32 = -2;
const RECEIVE_BUFFER_MIN: i32 = 32_767;
const RECEIVE_BUFFER_STEP: i32 = 16_384;

#[derive(Default)]
pub(super) struct ReceiveGrace(Option<(Instant, i32)>);

impl ReceiveGrace {
    const TIMEOUT: Duration = Duration::from_secs(8);

    pub(super) fn retry(&mut self, code: i32) -> Result<(), i32> {
        if !is_route_error(code) {
            return Err(code);
        }
        self.0.get_or_insert((Instant::now(), code));
        self.check()?;
        // Winsock can repeat a route failure immediately; do not spin.
        thread::sleep(Duration::from_millis(40));
        Ok(())
    }

    pub(super) fn check(&self) -> Result<(), i32> {
        match self.0 {
            Some((since, code)) if since.elapsed() >= Self::TIMEOUT => Err(code),
            _ => Ok(()),
        }
    }

    pub(super) fn received(&mut self) {
        self.0 = None;
    }
}

pub(super) fn is_route_error(code: i32) -> bool {
    matches!(
        code,
        WSAENETDOWN | WSAENETRESET | WSAENETUNREACH | WSAEHOSTUNREACH | WSAEHOSTDOWN
    )
}

/// A non-null address points to a live C sockaddr_storage. On success the caller
/// owns the bound Winsock socket and must close it after the media threads exit.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rust_udp_bind(
    family: i32,
    local: *const SOCKADDR_STORAGE,
    length: i32,
    receive_buffer: i32,
) -> SOCKET {
    let mut address = crate::socket::empty_address();
    let size = match u16::try_from(family) {
        Ok(AF_INET) => size_of::<SOCKADDR_IN>(),
        Ok(AF_INET6) => size_of::<SOCKADDR_IN6>(),
        _ => {
            unsafe { WSASetLastError(WSAEAFNOSUPPORT) };
            return INVALID_SOCKET;
        }
    };
    let family = family as u16;
    let local_family = if local.is_null() {
        0
    } else {
        unsafe { ptr::addr_of!((*local).ss_family).read() }
    };
    if local_family == 0 {
        address.ss_family = family;
    } else {
        if length != size as i32 || local_family != family {
            unsafe { WSASetLastError(WSAEINVAL) };
            return INVALID_SOCKET;
        }
        // Only the family-specific address is initialized by Winsock.
        let destination = &raw mut address;
        unsafe {
            ptr::copy_nonoverlapping(local.cast::<u8>(), destination.cast(), size);
            if family == AF_INET {
                (*destination.cast::<SOCKADDR_IN>()).sin_port = 0;
            } else {
                (*destination.cast::<SOCKADDR_IN6>()).sin6_port = 0;
            }
        }
    }
    match bind_udp(&address, size as i32, receive_buffer) {
        Ok(socket) => disown(socket),
        Err(error) => {
            unsafe { WSASetLastError(error) };
            INVALID_SOCKET
        }
    }
}

fn bind_udp(
    address: &SOCKADDR_STORAGE,
    length: i32,
    mut receive_buffer: i32,
) -> Result<OwnedSocket, i32> {
    let raw = unsafe { socket(i32::from(address.ss_family), SOCK_DGRAM, IPPROTO_UDP) };
    if raw == INVALID_SOCKET {
        return Err(unsafe { WSAGetLastError() });
    }
    let owner = unsafe { own(raw as _) };
    if unsafe { bind(raw, ptr::from_ref(address).cast::<SOCKADDR>(), length) } != 0 {
        return Err(unsafe { WSAGetLastError() });
    }
    crate::socket::ignore_udp_reset(raw);
    while receive_buffer > 0 {
        let result = unsafe {
            setsockopt(
                raw,
                SOL_SOCKET,
                SO_RCVBUF,
                (&raw const receive_buffer).cast(),
                size_of::<i32>() as i32,
            )
        };
        if result == 0 || receive_buffer <= RECEIVE_BUFFER_MIN {
            break;
        }
        receive_buffer = (receive_buffer - RECEIVE_BUFFER_STEP).max(RECEIVE_BUFFER_MIN);
    }
    Ok(owner)
}
/// The socket stays open for this call. The destination may be uninitialized
/// and must be writable for `size` bytes.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn beam_rust_udp_receive(
    socket: SOCKET,
    buffer: *mut u8,
    size: i32,
    use_select: bool,
    timeout_ms: i32,
) -> i32 {
    if buffer.is_null() || size <= 0 || timeout_ms < 0 {
        unsafe { WSASetLastError(WSAEINVAL) };
        return -1;
    }
    if use_select {
        // The caller could not set SO_RCVTIMEO on this socket.
        let mut read = FD_SET {
            fd_count: 1,
            ..Default::default()
        };
        read.fd_array[0] = socket;
        let timeout = TIMEVAL {
            tv_sec: timeout_ms / 1000,
            tv_usec: timeout_ms % 1000 * 1000,
        };
        let ready = unsafe { select(0, &mut read, ptr::null_mut(), ptr::null_mut(), &timeout) };
        if ready <= 0 {
            return ready;
        }
    }
    let result = unsafe { recvfrom(socket, buffer, size, 0, ptr::null_mut(), ptr::null_mut()) };
    if result >= 0 {
        return result;
    }
    match unsafe { WSAGetLastError() } {
        // The socket may report a previous ICMP Port Unreachable.
        WSAECONNRESET => 0,
        WSAEMSGSIZE => OVERSIZED_DATAGRAM,
        WSAEWOULDBLOCK | WSAEINTR | WSA_IO_PENDING | WSAETIMEDOUT if !use_select => 0,
        _ => result,
    }
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use std::{net::UdpSocket, os::windows::io::AsRawSocket, time::Duration};

    #[test]
    fn route_failure_budget_resets_only_after_a_datagram() {
        let start = Instant::now() - ReceiveGrace::TIMEOUT;
        let mut grace = ReceiveGrace(Some((start, WSAENETUNREACH)));
        assert_eq!(grace.retry(WSAEHOSTUNREACH), Err(WSAENETUNREACH));
        grace.received();
        assert_eq!(grace.check(), Ok(()));
        assert_eq!(grace.retry(WSAEINVAL), Err(WSAEINVAL));
    }

    #[test]
    fn binds_ephemeral_ipv4_and_ipv6_ports() {
        // Initialize Winsock as LiStartConnection does before binding.
        let _winsock = UdpSocket::bind("127.0.0.1:0").unwrap();
        for (family, expected) in [(AF_INET, "0.0.0.0"), (AF_INET6, "::")] {
            let raw = unsafe { beam_rust_udp_bind(i32::from(family), ptr::null(), 0, 1024 * 1024) };
            assert_ne!(raw, INVALID_SOCKET);
            let socket = UdpSocket::from(unsafe { own(raw as _) });
            let address = socket.local_addr().unwrap();
            assert_eq!(address.ip().to_string(), expected);
            assert_ne!(address.port(), 0);
        }
    }

    #[test]
    fn retains_the_selected_local_address_but_never_reuses_its_port() {
        use windows_sys::Win32::Networking::WinSock::getsockname;

        for (family, endpoint) in [(AF_INET, "127.0.0.1:0"), (AF_INET6, "[::1]:0")] {
            let existing = UdpSocket::bind(endpoint).unwrap();
            let mut address = SOCKADDR_STORAGE::default();
            let mut length = size_of::<SOCKADDR_STORAGE>() as i32;
            assert_eq!(
                unsafe {
                    getsockname(
                        existing.as_raw_socket() as SOCKET,
                        (&raw mut address).cast(),
                        &mut length,
                    )
                },
                0
            );
            let raw = unsafe { beam_rust_udp_bind(i32::from(family), &address, length, 0) };
            assert_ne!(raw, INVALID_SOCKET);
            let bound = UdpSocket::from(unsafe { own(raw as _) });
            let existing = existing.local_addr().unwrap();
            let bound = bound.local_addr().unwrap();
            assert_eq!(bound.ip(), existing.ip());
            assert_ne!(bound.port(), existing.port());
        }
    }

    #[test]
    fn timeout_and_select_receive_the_next_datagram_after_a_large_one() {
        for address in ["127.0.0.1:0", "[::1]:0"] {
            for use_select in [false, true] {
                let receiver = UdpSocket::bind(address).unwrap();
                let sender = UdpSocket::bind(address).unwrap();
                if !use_select {
                    receiver
                        .set_read_timeout(Some(Duration::from_millis(30)))
                        .unwrap();
                }
                let peer = receiver.local_addr().unwrap();
                let mut buffer = [0; 32];
                let receive = |buffer: &mut [u8]| unsafe {
                    beam_rust_udp_receive(
                        receiver.as_raw_socket() as SOCKET,
                        buffer.as_mut_ptr(),
                        buffer.len() as i32,
                        use_select,
                        30,
                    )
                };
                assert_eq!(receive(&mut buffer), 0);
                sender.send_to(&[0xed; 64], peer).unwrap();
                sender.send_to(b"RTP", peer).unwrap();
                assert_eq!(receive(&mut buffer), OVERSIZED_DATAGRAM);
                assert_eq!(receive(&mut buffer), 3);
                assert_eq!(&buffer[..3], b"RTP");
            }
        }
    }
}
