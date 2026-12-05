use crate::socket::{OwnedSocket};
use std::{
    slice,
    sync::Mutex,
    time::{Duration, Instant},
};

use crate::socket::{
    SOCKADDR_STORAGE, WSAEALREADY, WSAECONNRESET, WSAEINTR, WSAEINVAL, WSAENOTCONN, WSAETIMEDOUT,
};

use super::{media_ping, rtsp_tcp, transport};

const PORT: u16 = 47995;
const TIMEOUT: Duration = Duration::from_secs(10);
const HEADER: usize = 4;

type Cancelled = extern "C" fn() -> bool;

// Send and its optional reply are one transaction. The transport cancels the
// transaction and joins the recovery worker before taking the socket away.
static SOCKET: Mutex<Option<OwnedSocket>> = Mutex::new(None);

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_tcp_open(peer: *const SOCKADDR_STORAGE, length: i32) -> i32 {
    if transport::beam_connection_interrupted() {
        return WSAEINTR;
    }
    let Some(address) = (unsafe { media_ping::address_with_port(peer, length, PORT) }) else {
        return WSAEINVAL;
    };
    let mut owner = SOCKET
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if owner.is_some() {
        return WSAEALREADY;
    }
    match rtsp_tcp::connect_once(
        &address,
        length,
        Instant::now() + TIMEOUT,
        transport::beam_connection_interrupted,
    ) {
        Ok(socket) => {
            *owner = Some(socket);
            0
        }
        Err(error) => error,
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn beam_control_tcp_close() {
    SOCKET
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .take();
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_tcp_send(
    kind: u16,
    length: i16,
    payload: *const u8,
    expect_reply: bool,
) -> i32 {
    let bytes = match length {
        0 => &[],
        n if n > 0 && !payload.is_null() => unsafe { slice::from_raw_parts(payload, n as usize) },
        _ => return WSAEINVAL,
    };
    let owner = SOCKET
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let Some(socket) = owner.as_ref() else {
        return WSAENOTCONN;
    };
    exchange(
        socket,
        kind,
        bytes,
        expect_reply,
        TIMEOUT,
        transport::beam_connection_interrupted,
    )
    .err()
    .unwrap_or(0)
}

fn exchange(
    socket: &OwnedSocket,
    kind: u16,
    payload: &[u8],
    expect_reply: bool,
    timeout: Duration,
    cancelled: Cancelled,
) -> Result<(), i32> {
    let length = i16::try_from(payload.len()).map_err(|_| WSAEINVAL)?;
    let size = HEADER + payload.len();
    let mut small = [0; 64];
    let mut large;
    let packet = if size <= small.len() {
        &mut small[..size]
    } else {
        large = vec![0; size];
        &mut large[..]
    };
    packet[..2].copy_from_slice(&kind.to_le_bytes());
    packet[2..HEADER].copy_from_slice(&length.to_le_bytes());
    packet[HEADER..].copy_from_slice(payload);
    rtsp_tcp::write_message(socket, packet, timeout, cancelled)?;
    if !expect_reply {
        return Ok(());
    }
    let deadline = Instant::now() + timeout;
    let mut buffer = [0; 512];
    read_exact(socket, &mut buffer[..HEADER], deadline, cancelled)?;
    let mut remaining = usize::from(u16::from_le_bytes([buffer[2], buffer[3]]));
    while remaining > 0 {
        let chunk = remaining.min(buffer.len());
        read_exact(socket, &mut buffer[..chunk], deadline, cancelled)?;
        remaining -= chunk;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        io::{Read, Write},
        net::{TcpListener, TcpStream},
        thread,
    };

    extern "C" fn active() -> bool {
        false
    }

    fn loopback() -> (OwnedSocket, TcpStream) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let client = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        client.set_nonblocking(true).unwrap();
        let (server, _) = listener.accept().unwrap();
        server.set_nodelay(true).unwrap();
        server
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        (client.into(), server)
    }

    #[test]
    fn fragmented_reply_is_drained_before_the_next_command() {
        let (client, mut host) = loopback();
        let worker = thread::spawn(move || {
            let mut first = [0; 6];
            host.read_exact(&mut first).unwrap();
            assert_eq!(first, [0x34, 0x12, 2, 0, 0x77, 0x78]);
            // Report 513 bytes so the payload spans the discard buffer.
            host.write_all(&[0x34, 0x12, 1]).unwrap();
            thread::sleep(Duration::from_millis(12));
            host.write_all(&[2, 1, 2, 3]).unwrap();
            thread::sleep(Duration::from_millis(12));
            host.write_all(&[0; 510]).unwrap();
            let mut next = [0; 4];
            host.read_exact(&mut next).unwrap();
            assert_eq!(next, [0x22, 0x11, 0, 0]);
        });
        let timeout = Duration::from_secs(2);
        exchange(&client, 0x1234, &[0x77, 0x78], true, timeout, active).unwrap();
        exchange(&client, 0x1122, &[], false, timeout, active).unwrap();
        worker.join().unwrap();
    }

    #[test]
    fn eof_during_a_reply_does_not_count_as_success() {
        let (client, mut host) = loopback();
        let worker = thread::spawn(move || {
            host.read_exact(&mut [0; 4]).unwrap();
            host.write_all(&[0x34, 0x12, 2, 0, 1]).unwrap();
        });
        assert_eq!(
            exchange(&client, 0x1234, &[], true, Duration::from_secs(2), active),
            Err(WSAECONNRESET)
        );
        worker.join().unwrap();
    }
}

fn read_exact(
    socket: &OwnedSocket,
    mut buffer: &mut [u8],
    deadline: Instant,
    cancelled: Cancelled,
) -> Result<(), i32> {
    while !buffer.is_empty() {
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(WSAETIMEDOUT);
        }
        let count = rtsp_tcp::read_chunk(socket, buffer, remaining, cancelled)?;
        if count == 0 {
            return Err(WSAECONNRESET);
        }
        buffer = &mut buffer[count..];
    }
    Ok(())
}
