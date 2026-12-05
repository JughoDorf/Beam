//! The shared calls take WinSock-shaped arguments. Translate to the exact
//! Bionic sockaddr ABI and POSIX errno at this boundary.
#![allow(non_snake_case, non_camel_case_types)]

pub(in crate::socket) use std::os::fd::OwnedFd;
use std::os::fd::{AsRawFd, FromRawFd, IntoRawFd};
pub type OwnedSocket = OwnedFd;
pub type SOCKET = libc::c_int;
pub type SOCKADDR = libc::sockaddr;
pub type SOCKADDR_IN = libc::sockaddr_in;
pub type SOCKADDR_IN6 = libc::sockaddr_in6;
pub type SOCKADDR_STORAGE = libc::sockaddr_storage;

pub use libc::{
    IP_MTU_DISCOVER, IP_PMTUDISC_DONT, IPPROTO_IP, IPPROTO_IPV6, IPPROTO_TCP, IPPROTO_UDP,
    IPV6_MTU_DISCOVER, SO_ERROR, SO_RCVBUF, SOCK_DGRAM, SOCK_STREAM, SOL_SOCKET, TCP_NODELAY,
};
pub const AF_INET: u16 = libc::AF_INET as u16;
pub const AF_INET6: u16 = libc::AF_INET6 as u16;
pub const FIONBIO: libc::c_int = libc::FIONBIO as libc::c_int;
pub const INVALID_SOCKET: SOCKET = -1;
pub use libc::{
    EAFNOSUPPORT as WSAEAFNOSUPPORT, EAGAIN as WSAEWOULDBLOCK, EALREADY as WSAEALREADY,
    ECONNREFUSED as WSAECONNREFUSED, ECONNRESET as WSAECONNRESET, EHOSTDOWN as WSAEHOSTDOWN,
    EHOSTUNREACH as WSAEHOSTUNREACH, EINPROGRESS as WSA_IO_PENDING, EINTR as WSAEINTR,
    EINVAL as WSAEINVAL, EMSGSIZE as WSAEMSGSIZE, ENETDOWN as WSAENETDOWN,
    ENETRESET as WSAENETRESET, ENETUNREACH as WSAENETUNREACH, ENOBUFS as WSAENOBUFS,
    ENOTCONN as WSAENOTCONN, ETIMEDOUT as WSAETIMEDOUT,
};

#[derive(Clone, Copy)]
pub struct FD_SET {
    pub fd_count: u32,
    pub fd_array: [SOCKET; 1],
}
impl Default for FD_SET {
    fn default() -> Self {
        Self {
            fd_count: 0,
            fd_array: [-1],
        }
    }
}

pub struct TIMEVAL {
    pub tv_sec: i32,
    pub tv_usec: i32,
}

pub unsafe fn own(fd: SOCKET) -> OwnedSocket {
    unsafe { OwnedFd::from_raw_fd(fd) }
}
pub fn disown(socket: OwnedSocket) -> SOCKET {
    socket.into_raw_fd()
}
pub fn raw_socket(socket: &OwnedSocket) -> SOCKET {
    socket.as_raw_fd()
}
pub fn empty_address() -> SOCKADDR_STORAGE {
    unsafe { std::mem::zeroed() }
}
// Bionic does not have Winsock's asynchronous UDP reset notification.
pub fn ignore_udp_reset(_: SOCKET) {}
pub fn prioritize_input() {
    // nice is per-thread under Android. The app already runs in the foreground
    // scheduler group. The optional boost does not require a separate service.
    unsafe { libc::setpriority(libc::PRIO_PROCESS, 0, -4) };
}

pub unsafe fn WSAGetLastError() -> i32 {
    unsafe { *libc::__errno() }
}
pub unsafe fn WSASetLastError(error: i32) {
    unsafe { *libc::__errno() = error }
}

pub unsafe fn socket(family: i32, kind: i32, protocol: i32) -> SOCKET {
    unsafe { libc::socket(family, kind | libc::SOCK_CLOEXEC, protocol) }
}
pub unsafe fn bind(fd: SOCKET, address: *const SOCKADDR, length: i32) -> i32 {
    unsafe { libc::bind(fd, address, length as libc::socklen_t) }
}
pub unsafe fn connect(fd: SOCKET, address: *const SOCKADDR, length: i32) -> i32 {
    let result = unsafe { libc::connect(fd, address, length as libc::socklen_t) };
    if result < 0 && unsafe { WSAGetLastError() } == libc::EINPROGRESS {
        unsafe { WSASetLastError(WSAEWOULDBLOCK) };
    }
    result
}
pub unsafe fn ioctlsocket(fd: SOCKET, _: libc::c_int, enabled: *mut u32) -> i32 {
    let flags = unsafe { libc::fcntl(fd, libc::F_GETFL) };
    if flags < 0 {
        return -1;
    }
    let flags = if unsafe { *enabled } != 0 {
        flags | libc::O_NONBLOCK
    } else {
        flags & !libc::O_NONBLOCK
    };
    unsafe { libc::fcntl(fd, libc::F_SETFL, flags) }
}
pub unsafe fn setsockopt(fd: SOCKET, level: i32, option: i32, value: *const u8, size: i32) -> i32 {
    unsafe { libc::setsockopt(fd, level, option, value.cast(), size as libc::socklen_t) }
}
pub unsafe fn getsockopt(
    fd: SOCKET,
    level: i32,
    option: i32,
    value: *mut u8,
    size: *mut i32,
) -> i32 {
    let mut length = unsafe { *size } as libc::socklen_t;
    let result = unsafe { libc::getsockopt(fd, level, option, value.cast(), &mut length) };
    if result == 0 {
        unsafe { *size = length as i32 };
    }
    result
}

/// All shared callers wait on one socket. poll also works for descriptors
/// above FD_SETSIZE and reports hangup/error to a connecting socket.
pub unsafe fn select(
    _: i32,
    read: *mut FD_SET,
    write: *mut FD_SET,
    error: *mut FD_SET,
    timeout: *const TIMEVAL,
) -> i32 {
    let mut fd = libc::pollfd {
        fd: -1,
        events: 0,
        revents: 0,
    };
    for (set, event) in [(read, libc::POLLIN), (write, libc::POLLOUT), (error, 0)] {
        if let Some(set) = unsafe { set.as_ref() }
            && set.fd_count == 1
        {
            fd.fd = set.fd_array[0];
            fd.events |= event;
        }
    }
    let wait = unsafe { timeout.as_ref() }.map_or(-1, |time| {
        time.tv_sec
            .saturating_mul(1000)
            .saturating_add((time.tv_usec + 999) / 1000)
    });
    let result = unsafe { libc::poll(&mut fd, 1, wait) };
    if result > 0 && fd.revents & libc::POLLNVAL != 0 {
        unsafe { WSASetLastError(libc::EBADF) };
        return -1;
    }
    result
}
pub unsafe fn recv(fd: SOCKET, buffer: *mut u8, len: i32, flags: i32) -> i32 {
    unsafe { libc::recv(fd, buffer.cast(), len as usize, flags) as i32 }
}
pub unsafe fn send(fd: SOCKET, buffer: *const u8, len: i32, flags: i32) -> i32 {
    unsafe { libc::send(fd, buffer.cast(), len as usize, flags | libc::MSG_NOSIGNAL) as i32 }
}
pub unsafe fn recvfrom(
    fd: SOCKET,
    buffer: *mut u8,
    len: i32,
    flags: i32,
    addr: *mut SOCKADDR,
    addrlen: *mut libc::socklen_t,
) -> i32 {
    let received = unsafe {
        libc::recvfrom(
            fd,
            buffer.cast(),
            len as usize,
            flags | libc::MSG_TRUNC,
            addr,
            addrlen,
        )
    };
    if received > len as isize {
        unsafe { WSASetLastError(WSAEMSGSIZE) };
        -1
    } else {
        received as i32
    }
}
pub unsafe fn sendto(
    fd: SOCKET,
    buffer: *const u8,
    len: i32,
    flags: i32,
    addr: *const SOCKADDR,
    addrlen: i32,
) -> i32 {
    unsafe {
        libc::sendto(
            fd,
            buffer.cast(),
            len as usize,
            flags | libc::MSG_NOSIGNAL,
            addr,
            addrlen as libc::socklen_t,
        ) as i32
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{net::UdpSocket, time::Duration};

    #[test]
    fn oversized_udp_does_not_consume_the_following_packet() {
        let rx = UdpSocket::bind("127.0.0.1:0").unwrap();
        let tx = UdpSocket::bind("127.0.0.1:0").unwrap();
        rx.set_read_timeout(Some(Duration::from_secs(1))).unwrap();
        let peer = rx.local_addr().unwrap();
        tx.send_to(&[1; 32], peer).unwrap();
        tx.send_to(b"ok", peer).unwrap();
        let mut buffer = [0; 8];
        let read = |buf: &mut [u8]| unsafe {
            recvfrom(
                rx.as_raw_fd(),
                buf.as_mut_ptr(),
                buf.len() as i32,
                0,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
            )
        };
        assert_eq!(read(&mut buffer), -1);
        assert_eq!(unsafe { WSAGetLastError() }, WSAEMSGSIZE);
        assert_eq!(read(&mut buffer), 2);
        assert_eq!(&buffer[..2], b"ok");
    }
}
