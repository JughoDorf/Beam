use super::rtsp_tcp;
use ring::aead::{AES_128_GCM, Aad, LessSafeKey, Nonce, Tag, UnboundKey};
use std::{ffi::c_void, slice, time::Duration};
use crate::socket::{
    AF_INET, AF_INET6, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_STORAGE, WSAECONNRESET, WSAEINVAL,
    WSAEMSGSIZE, WSAENOBUFS,
};

pub(super) const PREFIX: usize = 24;
const ENCRYPTED: u32 = 1 << 31;
const MAX_RESPONSE: usize = 1024 * 1024;

fn key(bytes: &[u8; 16]) -> Option<LessSafeKey> {
    UnboundKey::new(&AES_128_GCM, bytes)
        .ok()
        .map(LessSafeKey::new)
}

fn nonce(sequence: u32, direction: u8) -> Nonce {
    let mut bytes = [0; 12];
    bytes[..4].copy_from_slice(&sequence.to_le_bytes());
    bytes[10] = direction;
    bytes[11] = b'R';
    Nonce::assume_unique_for_key(bytes)
}

fn seal(packet: &mut [u8], key_bytes: &[u8; 16], sequence: u32, direction: u8) -> Option<()> {
    let length = packet.len().checked_sub(PREFIX)?;
    if length == 0 || length >= ENCRYPTED as usize {
        return None;
    }
    let (header, body) = packet.split_at_mut(PREFIX);
    let tag = key(key_bytes)?
        .seal_in_place_separate_tag(nonce(sequence, direction), Aad::empty(), body)
        .ok()?;
    header[..4].copy_from_slice(&(ENCRYPTED | length as u32).to_be_bytes());
    header[4..8].copy_from_slice(&sequence.to_be_bytes());
    header[8..].copy_from_slice(tag.as_ref());
    Some(())
}

pub(super) fn open<'a>(
    packet: &'a mut [u8],
    key_bytes: &[u8; 16],
    direction: u8,
) -> Option<&'a mut [u8]> {
    if !(PREFIX + 1..=MAX_RESPONSE).contains(&packet.len()) {
        return None;
    }
    let (header, body) = packet.split_at_mut(PREFIX);
    let flags = u32::from_be_bytes(header[..4].try_into().ok()?);
    if flags != (ENCRYPTED | body.len() as u32) {
        return None;
    }
    let sequence = u32::from_be_bytes(header[4..8].try_into().ok()?);
    let tag = Tag::try_from(&header[8..]).ok()?;
    key(key_bytes)?
        .open_in_place_separate_tag(nonce(sequence, direction), Aad::empty(), tag, body, 0..)
        .ok()
}

fn collect(mut read: impl FnMut(&mut [u8]) -> Result<usize, i32>) -> Result<Vec<u8>, i32> {
    let mut response = Vec::new();
    let mut chunk = [0; 16 * 1024];
    loop {
        let space = (MAX_RESPONSE - response.len()).min(chunk.len());
        let size = read(&mut chunk[..space.max(1)])?;
        if size == 0 {
            return Ok(response);
        }
        if size > space {
            return Err(WSAEMSGSIZE);
        }
        response.try_reserve(size).map_err(|_| WSAENOBUFS)?;
        response.extend_from_slice(&chunk[..size]);
    }
}

type Parse = unsafe extern "C" fn(*mut c_void, *mut u8, i32) -> bool;

pub(super) fn transact(
    address: &SOCKADDR_STORAGE,
    length: i32,
    request: &[u8],
    crypto: Option<(&[u8; 16], u32)>,
    connect_timeout: Duration,
    io_timeout: Duration,
    cancelled: extern "C" fn() -> bool,
) -> Result<Vec<u8>, i32> {
    let mut encrypted = Vec::new();
    let outgoing = if let Some((key, seq)) = crypto {
        encrypted
            .try_reserve_exact(PREFIX + request.len())
            .map_err(|_| WSAENOBUFS)?;
        encrypted.resize(PREFIX, 0);
        encrypted.extend_from_slice(request);
        seal(&mut encrypted, key, seq, b'C').ok_or(WSAEINVAL)?;
        encrypted.as_slice()
    } else {
        request
    };
    let socket = rtsp_tcp::connect_until(address, length, connect_timeout, cancelled)?;
    rtsp_tcp::write_message(&socket, outgoing, io_timeout, cancelled)?;
    collect(|chunk| rtsp_tcp::read_chunk(&socket, chunk, io_timeout, cancelled))
}

/// The caller retains the address, request, and optional key until return.
/// The callback copies the response before Rust frees the message buffer.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_transact_tcp(
    address: &SOCKADDR_STORAGE,
    address_len: i32,
    input: *const u8,
    input_len: i32,
    key_bytes: *const [u8; 16],
    sequence: u32,
    connect_seconds: i32,
    io_seconds: i32,
    cancelled: extern "C" fn() -> bool,
    parse: Parse,
    context: *mut c_void,
    error: &mut i32,
) -> bool {
    if !(1..=(MAX_RESPONSE - PREFIX) as i32).contains(&input_len)
        || input.is_null()
        || !(1..=300).contains(&connect_seconds)
        || !(1..=300).contains(&io_seconds)
        || !((address.ss_family == AF_INET && address_len == size_of::<SOCKADDR_IN>() as i32)
            || (address.ss_family == AF_INET6 && address_len == size_of::<SOCKADDR_IN6>() as i32))
    {
        *error = WSAEINVAL;
        return false;
    }
    let request = unsafe { slice::from_raw_parts(input, input_len as usize) };
    let crypto = unsafe { key_bytes.as_ref() }.map(|key| (key, sequence));
    let reply = transact(
        address,
        address_len,
        request,
        crypto,
        Duration::from_secs(connect_seconds as u64),
        Duration::from_secs(io_seconds as u64),
        cancelled,
    );
    let mut reply = match reply {
        Ok(reply) if !reply.is_empty() => reply,
        Ok(_) => {
            *error = WSAECONNRESET;
            return false;
        }
        Err(code) => {
            *error = code;
            return false;
        }
    };
    let plaintext = if let Some((key, _)) = crypto {
        let Some(message) = open(&mut reply, key, b'H') else {
            *error = WSAEINVAL;
            return false;
        };
        message
    } else {
        &mut reply
    };
    unsafe { parse(context, plaintext.as_mut_ptr(), plaintext.len() as i32) }
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use std::{
        io::{Read, Write},
        net::{Ipv4Addr, TcpListener},
        sync::atomic::{AtomicBool, Ordering},
        thread,
    };
    use windows_sys::Win32::Networking::WinSock::WSAEINTR;

    extern "C" fn running() -> bool {
        false
    }

    fn localhost(port: u16) -> SOCKADDR_STORAGE {
        let mut address = SOCKADDR_STORAGE::default();
        let ipv4 = (&raw mut address).cast::<SOCKADDR_IN>();
        unsafe {
            (*ipv4).sin_family = AF_INET;
            (*ipv4).sin_port = port.to_be();
            (*ipv4).sin_addr.S_un.S_addr = u32::from_ne_bytes(Ipv4Addr::LOCALHOST.octets());
        }
        address
    }

    #[test]
    fn envelope_authenticates_direction_sequence_size_and_payload() {
        let mut message = [0; PREFIX + 17];
        message[PREFIX..].copy_from_slice(b"RTSP/1.0 200 OK\r\n");
        let key = [3; 16];
        seal(&mut message, &key, 0x01020304, b'H').unwrap();
        assert_eq!(&message[..8], &[0x80, 0, 0, 17, 1, 2, 3, 4]);
        assert!(open(&mut message.clone(), &key, b'C').is_none());
        assert!(open(&mut message.clone()[..PREFIX + 16], &key, b'H').is_none());
        let mut changed = message;
        changed[7] = 0;
        assert!(open(&mut changed, &key, b'H').is_none());
        assert_eq!(
            open(&mut message, &key, b'H').unwrap(),
            b"RTSP/1.0 200 OK\r\n"
        );
    }

    #[test]
    fn receives_fragmented_response_and_bounds_the_buffer() {
        let mut response = b"RTSP/1.0".as_slice();
        let result = collect(|buffer| {
            let (next, remaining) = response.split_at(response.len().min(3));
            buffer[..next.len()].copy_from_slice(next);
            response = remaining;
            Ok(next.len())
        });
        assert_eq!(result.unwrap(), b"RTSP/1.0");
        assert_eq!(collect(|buffer| Ok(buffer.len())), Err(WSAEMSGSIZE));
    }

    #[test]
    fn exchanges_a_multichunk_request_and_reads_until_the_peer_closes() {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let address = localhost(listener.local_addr().unwrap().port());
        listener.set_nonblocking(true).unwrap();
        let message: Vec<u8> = (0..1700).map(|n| n as u8).collect();
        let deadline = Duration::from_secs(2);
        thread::scope(|scope| {
            let request = &message;
            let server = scope.spawn(move || {
                let expires = std::time::Instant::now() + deadline;
                let mut client = loop {
                    match listener.accept() {
                        Ok((client, _)) => break client,
                        Err(error)
                            if error.kind() == std::io::ErrorKind::WouldBlock
                                && std::time::Instant::now() < expires =>
                        {
                            thread::sleep(Duration::from_millis(5));
                        }
                        Err(error) => panic!("local RTSP fixture: {error}"),
                    }
                };
                client.set_nonblocking(false).unwrap();
                client.set_read_timeout(Some(deadline)).unwrap();
                let mut received = vec![0; request.len()];
                client.read_exact(&mut received).unwrap();
                assert_eq!(received.as_slice(), request.as_slice());
                client.write_all(b"RTSP/1.0 200 OK\r\n").unwrap();
                client.write_all(b"CSeq: 1\r\n\r\n").unwrap();
            });
            let response = transact(
                &address,
                size_of::<SOCKADDR_IN>() as i32,
                &message,
                None,
                deadline,
                deadline,
                running,
            )
            .unwrap();
            assert_eq!(response, b"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n");
            server.join().unwrap();
        });
    }

    #[test]
    fn cancellation_wakes_a_waiting_tcp_read() {
        static CANCEL: AtomicBool = AtomicBool::new(false);
        extern "C" fn cancelled() -> bool {
            CANCEL.load(Ordering::Acquire)
        }
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let address = localhost(listener.local_addr().unwrap().port());
        let deadline = Duration::from_secs(2);
        let client = rtsp_tcp::connect_until(
            &address,
            size_of::<SOCKADDR_IN>() as i32,
            deadline,
            cancelled,
        )
        .unwrap();
        let (peer, _) = listener.accept().unwrap();
        let worker = thread::spawn(|| {
            thread::sleep(Duration::from_millis(40));
            CANCEL.store(true, Ordering::Release);
        });
        assert_eq!(
            rtsp_tcp::read_chunk(&client, &mut [0; 5], deadline, cancelled),
            Err(WSAEINTR),
        );
        worker.join().unwrap();
        drop(peer);
    }
}
