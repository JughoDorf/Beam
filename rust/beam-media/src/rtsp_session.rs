use std::{
    ffi::{CStr, c_char, c_void},
    io::Write,
    slice,
    time::Duration,
};

use crate::socket::{
    AF_INET, AF_INET6, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_STORAGE, WSAECONNRESET, WSAEINVAL,
};

use super::rtsp_exchange;

const CONTROL: &str = "streamid=control/13/0";
const SETUP_HEADERS: &str = concat!(
    "Transport: unicast;X-GS-ClientPort=50000-50001\r\n",
    "If-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT\r\n"
);
const PING_BYTES: usize = 16;

type Cancel = extern "C" fn() -> bool;

#[repr(C)]
struct Setup {
    port: u16,
    ping: [u8; PING_BYTES],
    connect_data: u32,
}

#[repr(C)]
struct Hooks {
    context: *mut c_void,
    describe: unsafe extern "C" fn(*mut c_void, *const u8, i32) -> bool,
    setup: unsafe extern "C" fn(u8, &Setup) -> i32,
    sdp: unsafe extern "C" fn(&mut i32) -> *mut u8,
    free_sdp: unsafe extern "C" fn(*mut u8),
    cancelled: Cancel,
}

struct Server<'a> {
    address: &'a SOCKADDR_STORAGE,
    address_len: i32,
    key: &'a [u8; 16],
    host: &'a str,
    target: &'a str,
    sequence: u32,
    cancelled: Cancel,
}

struct Reply {
    body: usize,
    bytes: Vec<u8>,
}

impl Reply {
    fn parse(bytes: Vec<u8>, sequence: u32) -> Result<Self, i32> {
        let at = bytes
            .windows(4)
            .position(|line| line == b"\r\n\r\n")
            .ok_or(WSAEINVAL)?;
        let header = std::str::from_utf8(&bytes[..at]).map_err(|_| WSAEINVAL)?;
        let status = header
            .lines()
            .next()
            .and_then(|line| line.strip_prefix("RTSP/1.0 "))
            .and_then(|line| line.split_ascii_whitespace().next())
            .and_then(|code| code.parse::<u16>().ok())
            .filter(|code| (100..=599).contains(code))
            .ok_or(WSAEINVAL)?;
        if status != 200 {
            return Err(i32::from(status));
        }
        let reply = Self {
            body: at + 4,
            bytes,
        };
        if reply.header("CSeq").and_then(|value| value.parse().ok()) != Some(sequence) {
            return Err(WSAEINVAL);
        }
        // Older hosts delimit DESCRIBE by closing TCP and omit Content-Length.
        if let Some(length) = reply.header("Content-Length")
            && length.parse::<usize>().ok() != Some(reply.body().len())
        {
            return Err(WSAEINVAL);
        }
        Ok(reply)
    }

    fn header(&self, field: &str) -> Option<&str> {
        // The header block was validated by parse.
        std::str::from_utf8(&self.bytes[..self.body - 4])
            .ok()?
            .lines()
            .skip(1)
            .filter_map(|line| line.split_once(':'))
            .find(|(name, _)| name.eq_ignore_ascii_case(field))
            .map(|(_, value)| value.trim())
    }

    fn body(&self) -> &[u8] {
        &self.bytes[self.body..]
    }

    fn session(&self) -> Result<&str, i32> {
        self.header("Session")
            .and_then(|value| value.split(';').next())
            .map(str::trim)
            .filter(|token| {
                !token.is_empty()
                    && token.len() <= 256
                    && token.bytes().all(|byte| byte.is_ascii_graphic())
            })
            .ok_or(WSAEINVAL)
    }

    fn setup(&self, default_port: u16) -> Setup {
        let port = self
            .header("Transport")
            .and_then(|header| {
                header
                    .split(';')
                    .filter_map(|field| field.trim().split_once('='))
                    .find(|(name, _)| name.eq_ignore_ascii_case("server_port"))
                    .and_then(|(_, value)| value.split('-').next()?.trim().parse::<u16>().ok())
                    .filter(|port| *port != 0)
            })
            .unwrap_or(default_port);
        let ping = self
            .header("X-SS-Ping-Payload")
            .and_then(|payload| payload.as_bytes().try_into().ok())
            .unwrap_or_default();
        let connect_data = self
            .header("X-SS-Connect-Data")
            .and_then(|data| {
                if let Some(hex) = data.strip_prefix("0x").or_else(|| data.strip_prefix("0X")) {
                    u32::from_str_radix(hex, 16).ok()
                } else {
                    data.parse().ok()
                }
            })
            .unwrap_or_default();
        Setup {
            port,
            ping,
            connect_data,
        }
    }
}

impl Server<'_> {
    fn request(
        &mut self,
        method: &str,
        target: &str,
        session: Option<&str>,
        headers: &str,
        body: &[u8],
    ) -> Result<Reply, i32> {
        self.sequence += 1;
        let mut query = Vec::with_capacity(512 + body.len());
        write!(
            query,
            "{method} {target} RTSP/1.0\r\nCSeq: {}\r\nX-GS-ClientVersion: 14\r\nHost: {}\r\n",
            self.sequence, self.host
        )
        .map_err(|_| WSAEINVAL)?;
        if let Some(session) = session {
            write!(query, "Session: {session}\r\n").map_err(|_| WSAEINVAL)?;
        }
        query.extend_from_slice(headers.as_bytes());
        if !body.is_empty() {
            write!(query, "Content-length: {}\r\n", body.len()).map_err(|_| WSAEINVAL)?;
        }
        query.extend_from_slice(b"\r\n");
        query.extend_from_slice(body);
        let mut encrypted = rtsp_exchange::transact(
            self.address,
            self.address_len,
            &query,
            Some((self.key, self.sequence)),
            Duration::from_secs(10),
            Duration::from_secs(15),
            self.cancelled,
        )?;
        if encrypted.is_empty() {
            return Err(WSAECONNRESET);
        }
        rtsp_exchange::open(&mut encrypted, self.key, b'H').ok_or(WSAEINVAL)?;
        encrypted.drain(..rtsp_exchange::PREFIX);
        Reply::parse(encrypted, self.sequence)
    }
}

/// The C startup thread owns all hook state, the address and the key until return.
/// Hooks do not retain buffers supplied by this function.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_start_session(
    address: &SOCKADDR_STORAGE,
    address_len: i32,
    host: *const c_char,
    target: *const c_char,
    key: &[u8; 16],
    hooks: &Hooks,
) -> i32 {
    // This entry point is used for modern encrypted TCP only.
    if !((address.ss_family == AF_INET && address_len == size_of::<SOCKADDR_IN>() as i32)
        || (address.ss_family == AF_INET6 && address_len == size_of::<SOCKADDR_IN6>() as i32))
    {
        return WSAEINVAL;
    }
    if host.is_null() || target.is_null() {
        return WSAEINVAL;
    }
    let host = unsafe { CStr::from_ptr(host) };
    let target = unsafe { CStr::from_ptr(target) };
    let fields = host.to_str().ok().zip(target.to_str().ok());
    let Some((host, target)) = fields.filter(|(host, target)| {
        [host, target]
            .iter()
            .all(|field| !field.is_empty() && field.bytes().all(|b| b.is_ascii_graphic()))
    }) else {
        return WSAEINVAL;
    };
    let mut server = Server {
        address,
        address_len,
        key,
        host,
        target,
        sequence: 0,
        cancelled: hooks.cancelled,
    };
    start(&mut server, hooks).err().unwrap_or(0)
}

fn install_setup(hooks: &Hooks, stream: u8, setup: &Setup) -> Result<(), i32> {
    let result = unsafe { (hooks.setup)(stream, setup) };
    if result == 0 { Ok(()) } else { Err(result) }
}

fn start(server: &mut Server<'_>, hooks: &Hooks) -> Result<(), i32> {
    let target = server.target;
    server.request("OPTIONS", target, None, "", &[])?;
    let description = server.request(
        "DESCRIBE",
        target,
        None,
        "Accept: application/sdp\r\nIf-Modified-Since: Thu, 01 Jan 1970 00:00:00 GMT\r\n",
        &[],
    )?;
    let body = description.body();
    if body.is_empty()
        || !unsafe { (hooks.describe)(hooks.context, body.as_ptr(), body.len() as i32) }
    {
        return Err(WSAEINVAL);
    }
    let audio = server.request("SETUP", "streamid=audio/0/0", None, SETUP_HEADERS, &[])?;
    let session = audio.session()?;
    install_setup(hooks, 0, &audio.setup(48000))?;
    let video = server.request(
        "SETUP",
        "streamid=video/0/0",
        Some(session),
        SETUP_HEADERS,
        &[],
    )?;
    install_setup(hooks, 1, &video.setup(47998))?;
    let control = server.request("SETUP", CONTROL, Some(session), SETUP_HEADERS, &[])?;
    install_setup(hooks, 2, &control.setup(47999))?;
    let mut length = 0;
    let sdp = unsafe { (hooks.sdp)(&mut length) };
    if sdp.is_null() {
        return Err(WSAEINVAL);
    }
    let reply = if (1..=64 * 1024).contains(&length) {
        let body = unsafe { slice::from_raw_parts(sdp, length as usize) };
        server.request(
            "ANNOUNCE",
            CONTROL,
            Some(session),
            "Content-type: application/sdp\r\n",
            body,
        )
    } else {
        Err(WSAEINVAL)
    };
    unsafe { (hooks.free_sdp)(sdp) };
    reply?;
    server.request("PLAY", "/", Some(session), "", &[])?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validates_sequence_and_preserves_versioned_setup_headers() {
        let response = b"RTSP/1.0 200 OK\r\ncseq: 3\r\nTransport: unicast;server_port=49009-49010\r\nSession: 00110011;timeout=90\r\nX-SS-Ping-Payload: 0123456789abcdef\r\nX-SS-Connect-Data: 0x45abcd\r\n\r\n";
        assert!(matches!(Reply::parse(response.to_vec(), 2), Err(WSAEINVAL)));
        let reply = Reply::parse(response.to_vec(), 3).unwrap();
        assert_eq!(reply.session().unwrap(), "00110011");
        let setup = reply.setup(47998);
        assert_eq!(setup.port, 49009);
        assert_eq!(&setup.ping, b"0123456789abcdef");
        assert_eq!(setup.connect_data, 0x45abcd);
        let bad = b"RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 2\r\n\r\na";
        assert!(matches!(Reply::parse(bad.to_vec(), 1), Err(WSAEINVAL)));
    }
}
