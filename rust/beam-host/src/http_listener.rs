use socket2::{Domain, Protocol, Socket, Type};
use std::{
    ffi::{CStr, c_char},
    io,
    net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener},
    os::windows::io::{AsRawSocket, IntoRawSocket},
    ptr,
};
use windows_sys::Win32::{
    Foundation::{DUPLICATE_SAME_ACCESS, DuplicateHandle, HANDLE},
    Networking::WinSock::{
        FD_ACCEPT, FD_ACCEPT_BIT, INVALID_SOCKET, SOCKET, WSACloseEvent, WSACreateEvent,
        WSAEAFNOSUPPORT, WSAEINVAL, WSAEVENT, WSAEWOULDBLOCK, WSAEnumNetworkEvents, WSAEventSelect,
        WSAGetLastError, WSANETWORKEVENTS,
    },
    System::Threading::GetCurrentProcess,
};

struct Event(WSAEVENT);

impl Event {
    fn new() -> io::Result<Self> {
        let event = unsafe { WSACreateEvent() };
        if event == 0 {
            Err(winsock_error())
        } else {
            Ok(Self(event))
        }
    }

    fn duplicate(&self) -> io::Result<HANDLE> {
        let mut handle = ptr::null_mut();
        let process = unsafe { GetCurrentProcess() };
        if unsafe {
            DuplicateHandle(
                process,
                self.0 as HANDLE,
                process,
                &mut handle,
                0,
                0,
                DUPLICATE_SAME_ACCESS,
            )
        } != 0
        {
            Ok(handle)
        } else {
            Err(io::Error::last_os_error())
        }
    }
}

impl Drop for Event {
    fn drop(&mut self) {
        unsafe { WSACloseEvent(self.0) };
    }
}

struct Listener {
    socket: TcpListener,
    // The socket closes before the event is destroyed.
    event: Event,
}

impl Listener {
    fn bind(address: SocketAddr, reuse: bool) -> io::Result<Self> {
        let raw = Socket::new(
            Domain::for_address(address),
            Type::STREAM,
            Some(Protocol::TCP),
        )?;
        if address.is_ipv6() {
            raw.set_only_v6(false)?;
        }
        raw.set_reuse_address(reuse)?;
        raw.bind(&address.into())?;
        raw.listen(i32::MAX)?;
        let socket: TcpListener = raw.into();
        let event = Event::new()?;
        if unsafe { WSAEventSelect(socket.as_raw_socket() as SOCKET, event.0, FD_ACCEPT as i32) }
            != 0
        {
            return Err(winsock_error());
        }
        Ok(Self { socket, event })
    }

    fn accept(&self) -> io::Result<SOCKET> {
        let mut events = WSANETWORKEVENTS::default();
        if unsafe {
            WSAEnumNetworkEvents(
                self.socket.as_raw_socket() as SOCKET,
                self.event.0,
                &mut events,
            )
        } != 0
        {
            return Err(winsock_error());
        }
        if events.lNetworkEvents & FD_ACCEPT as i32 != 0 {
            let error = events.iErrorCode[FD_ACCEPT_BIT as usize];
            if error != 0 {
                return Err(io::Error::from_raw_os_error(error));
            }
        }
        let (stream, _) = self.socket.accept()?;
        // Winsock inherits the listener's event and nonblocking mode on accept.
        // Clear both before handing the socket to Asio for IOCP registration.
        if unsafe { WSAEventSelect(stream.as_raw_socket() as SOCKET, 0, 0) } != 0 {
            return Err(winsock_error());
        }
        stream.set_nonblocking(false)?;
        Ok(stream.into_raw_socket() as SOCKET)
    }
}

fn winsock_error() -> io::Error {
    io::Error::from_raw_os_error(unsafe { WSAGetLastError() })
}

fn bind(address: &str, port: u16, reuse: bool) -> io::Result<Listener> {
    if address.is_empty() {
        return match Listener::bind(SocketAddr::new(Ipv6Addr::UNSPECIFIED.into(), port), reuse) {
            Err(error) if error.raw_os_error() == Some(WSAEAFNOSUPPORT) => {
                Listener::bind(SocketAddr::new(Ipv4Addr::UNSPECIFIED.into(), port), reuse)
            }
            result => result,
        };
    }
    let address = address
        .parse::<IpAddr>()
        .map_err(|_| io::Error::from_raw_os_error(WSAEINVAL))?;
    Listener::bind(SocketAddr::new(address, port), reuse)
}

/// Returns the listener and a separately owned wait handle. The caller closes
/// the wait handle, then releases the listener after its accept callbacks stop.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_listener_open(
    address: *const c_char,
    port: u16,
    reuse: bool,
    actual_port: &mut u16,
    ipv6: &mut bool,
    wait: &mut HANDLE,
    error: &mut i32,
) -> *mut Listener {
    let result = (|| {
        let address = unsafe { CStr::from_ptr(address) }
            .to_str()
            .map_err(|_| io::Error::from_raw_os_error(WSAEINVAL))?;
        let listener = bind(address, port, reuse)?;
        let bound = listener.socket.local_addr()?;
        let wait = listener.event.duplicate()?;
        Ok((listener, bound, wait))
    })();
    match result {
        Ok((listener, bound, handle)) => {
            *actual_port = bound.port();
            *ipv6 = bound.is_ipv6();
            *wait = handle;
            *error = 0;
            Box::into_raw(Box::new(listener))
        }
        Err(failure) => {
            *error = io_error_code(failure);
            ptr::null_mut()
        }
    }
}

fn io_error_code(error: io::Error) -> i32 {
    if error.kind() == io::ErrorKind::WouldBlock {
        WSAEWOULDBLOCK
    } else {
        error.raw_os_error().unwrap_or(WSAEINVAL)
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_http_listener_accept(listener: &Listener, error: &mut i32) -> SOCKET {
    match listener.accept() {
        Ok(socket) => {
            *error = 0;
            socket
        }
        Err(failure) => {
            *error = io_error_code(failure);
            INVALID_SOCKET
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_listener_close(listener: *mut Listener) {
    if !listener.is_null() {
        drop(unsafe { Box::from_raw(listener) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        io::{Read, Write},
        net::TcpStream,
        os::windows::io::FromRawSocket,
        time::Duration,
    };
    use windows_sys::Win32::{
        Foundation::{CloseHandle, WAIT_OBJECT_0},
        System::Threading::WaitForSingleObject,
    };

    #[test]
    fn accepts_ipv4_and_ipv6_and_passes_an_independent_socket_to_the_caller() {
        for (address, peers) in [
            ("0.0.0.0", &["127.0.0.1"][..]),
            ("::", &["::1", "127.0.0.1"][..]),
        ] {
            let listener = bind(address, 0, false).unwrap();
            let port = listener.socket.local_addr().unwrap().port();
            let event = listener.event.duplicate().unwrap();
            assert_eq!(
                listener.accept().unwrap_err().kind(),
                io::ErrorKind::WouldBlock
            );
            for peer in peers {
                let mut sender =
                    TcpStream::connect((peer.parse::<IpAddr>().unwrap(), port)).unwrap();
                assert_eq!(unsafe { WaitForSingleObject(event, 2000) }, WAIT_OBJECT_0);
                let raw = listener.accept().unwrap();
                let mut receiver = unsafe { TcpStream::from_raw_socket(raw as _) };
                receiver
                    .set_read_timeout(Some(Duration::from_secs(2)))
                    .unwrap();
                sender.write_all(b"Beam").unwrap();
                let mut bytes = [0; 4];
                receiver.read_exact(&mut bytes).unwrap();
                assert_eq!(&bytes, b"Beam");
            }
            drop(listener);
            unsafe { CloseHandle(event) };
        }
    }

    #[test]
    fn releases_the_bound_address_after_stop() {
        let listener = bind("127.0.0.1", 0, false).unwrap();
        let port = listener.socket.local_addr().unwrap().port();
        assert!(bind("127.0.0.1", port, false).is_err());
        drop(listener);
        assert!(bind("127.0.0.1", port, false).is_ok());
    }
}
