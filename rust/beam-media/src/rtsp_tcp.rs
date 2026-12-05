use crate::socket::{OwnedSocket, own, raw_socket};
use std::{
    ptr, thread,
    time::{Duration, Instant},
};
use crate::socket::{
    AF_INET, AF_INET6, FD_SET, FIONBIO, INVALID_SOCKET, IP_MTU_DISCOVER, IP_PMTUDISC_DONT,
    IPPROTO_IP, IPPROTO_IPV6, IPPROTO_TCP, IPV6_MTU_DISCOVER, SO_ERROR, SOCK_STREAM, SOCKADDR,
    SOCKADDR_STORAGE, SOCKET, SOL_SOCKET, TCP_NODELAY, TIMEVAL, WSAECONNREFUSED, WSAECONNRESET,
    WSAEINTR, WSAEINVAL, WSAETIMEDOUT, WSAEWOULDBLOCK, WSAGetLastError, connect, getsockopt,
    ioctlsocket, recv, select, send, setsockopt, socket,
};

const RETRY_DELAY: Duration = Duration::from_millis(500);
const CANCEL_POLL: Duration = Duration::from_millis(100);
const TCPV4_MSS: usize = 536;

type Cancelled = extern "C" fn() -> bool;

fn option(socket: SOCKET, level: i32, name: i32, value: i32) {
    // PMTU and no-delay settings are best effort, as on the old socket path.
    unsafe { setsockopt(socket, level, name, (&raw const value).cast(), 4) };
}

fn wait(socket: SOCKET, write: bool, deadline: Instant, cancelled: Cancelled) -> Result<(), i32> {
    loop {
        if cancelled() {
            return Err(WSAEINTR);
        }
        let left = deadline
            .saturating_duration_since(Instant::now())
            .min(CANCEL_POLL);
        if left.is_zero() {
            return Err(WSAETIMEDOUT);
        }
        let mut ready = FD_SET {
            fd_count: 1,
            ..Default::default()
        };
        ready.fd_array[0] = socket;
        let mut errors = ready;
        let (readers, writers) = if write {
            (ptr::null_mut(), &raw mut ready)
        } else {
            (&raw mut ready, ptr::null_mut())
        };
        let timeout = TIMEVAL {
            tv_sec: 0,
            tv_usec: left.as_micros().max(1) as i32,
        };
        match unsafe { select(0, readers, writers, &mut errors, &timeout) } {
            n if n > 0 => return Ok(()),
            0 => {}
            _ => return Err(unsafe { WSAGetLastError() }),
        }
    }
}

pub(super) fn connect_once(
    address: &SOCKADDR_STORAGE,
    length: i32,
    deadline: Instant,
    cancelled: Cancelled,
) -> Result<OwnedSocket, i32> {
    let family = address.ss_family;
    let raw = unsafe { socket(i32::from(family), SOCK_STREAM, IPPROTO_TCP) };
    if raw == INVALID_SOCKET {
        return Err(unsafe { WSAGetLastError() });
    }
    let owner = unsafe { own(raw as _) };
    let mut enabled = 1;
    if unsafe { ioctlsocket(raw, FIONBIO, &mut enabled) } != 0 {
        return Err(unsafe { WSAGetLastError() });
    }
    let (level, name) = match family {
        AF_INET => (IPPROTO_IP, IP_MTU_DISCOVER),
        AF_INET6 => (IPPROTO_IPV6, IPV6_MTU_DISCOVER),
        _ => return Err(WSAEINVAL),
    };
    option(raw, level, name, IP_PMTUDISC_DONT);
    if unsafe {
        connect(
            raw,
            (address as *const SOCKADDR_STORAGE).cast::<SOCKADDR>(),
            length,
        )
    } < 0
    {
        let error = unsafe { WSAGetLastError() };
        if error != WSAEWOULDBLOCK {
            return Err(error);
        }
        wait(raw, true, deadline, cancelled)?;
        let mut pending = 0_i32;
        let mut size = 4;
        if unsafe {
            getsockopt(
                raw,
                SOL_SOCKET,
                SO_ERROR,
                (&raw mut pending).cast(),
                &mut size,
            )
        } != 0
        {
            return Err(unsafe { WSAGetLastError() });
        }
        if pending != 0 {
            return Err(pending);
        }
    }
    option(raw, IPPROTO_TCP, TCP_NODELAY, 1);
    Ok(owner)
}

pub(super) fn connect_until(
    address: &SOCKADDR_STORAGE,
    length: i32,
    timeout: Duration,
    cancelled: Cancelled,
) -> Result<OwnedSocket, i32> {
    let deadline = Instant::now() + timeout;
    loop {
        if cancelled() {
            return Err(WSAEINTR);
        }
        match connect_once(address, length, deadline, cancelled) {
            Err(WSAECONNREFUSED) => {}
            result => return result,
        }
        let now = Instant::now();
        if now >= deadline {
            return Err(WSAECONNREFUSED);
        }
        let retry = deadline.min(now + RETRY_DELAY);
        loop {
            if cancelled() {
                return Err(WSAEINTR);
            }
            let delay = retry.saturating_duration_since(Instant::now());
            if delay.is_zero() {
                break;
            }
            thread::sleep(delay.min(CANCEL_POLL));
        }
        if Instant::now() >= deadline {
            return Err(WSAECONNREFUSED);
        }
    }
}

pub(super) fn write_message(
    socket: &OwnedSocket,
    mut bytes: &[u8],
    idle_timeout: Duration,
    cancelled: Cancelled,
) -> Result<(), i32> {
    let raw = raw_socket(&socket);
    let mut deadline = Instant::now() + idle_timeout;
    while !bytes.is_empty() {
        if cancelled() {
            return Err(WSAEINTR);
        }
        // Keep the same 536-byte ceiling for each write in both address families.
        let amount = bytes.len().min(TCPV4_MSS) as i32;
        match unsafe { send(raw, bytes.as_ptr(), amount, 0) } {
            n if n > 0 => {
                bytes = &bytes[n as usize..];
                deadline = Instant::now() + idle_timeout;
            }
            0 => return Err(WSAECONNRESET),
            _ => {
                let error = unsafe { WSAGetLastError() };
                if error != WSAEWOULDBLOCK {
                    return Err(error);
                }
                wait(raw, true, deadline, cancelled)?;
            }
        }
    }
    Ok(())
}

pub(super) fn read_chunk(
    socket: &OwnedSocket,
    buffer: &mut [u8],
    idle_timeout: Duration,
    cancelled: Cancelled,
) -> Result<usize, i32> {
    let raw = raw_socket(&socket);
    let deadline = Instant::now() + idle_timeout;
    loop {
        if cancelled() {
            return Err(WSAEINTR);
        }
        let size = unsafe { recv(raw, buffer.as_mut_ptr(), buffer.len() as i32, 0) };
        if size >= 0 {
            return Ok(size as usize);
        }
        let error = unsafe { WSAGetLastError() };
        if error != WSAEWOULDBLOCK {
            return Err(error);
        }
        wait(raw, false, deadline, cancelled)?;
    }
}
