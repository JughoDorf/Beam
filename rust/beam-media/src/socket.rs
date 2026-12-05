//! OS socket bindings for the shared RTSP, control and RTP state machines.
#[cfg(windows)]
pub(super) use std::os::windows::io::OwnedSocket;
#[cfg(windows)]
pub(super) use windows_sys::Win32::Networking::WinSock::*;

#[cfg(target_os = "android")]
mod posix;
#[cfg(target_os = "android")]
pub(super) use posix::*;

#[cfg(windows)]
pub unsafe fn own(socket: SOCKET) -> OwnedSocket {
    use std::os::windows::io::FromRawSocket;
    unsafe { OwnedSocket::from_raw_socket(socket as _) }
}

#[cfg(windows)]
pub fn raw_socket(socket: &OwnedSocket) -> SOCKET {
    use std::os::windows::io::AsRawSocket;
    socket.as_raw_socket() as SOCKET
}

#[cfg(windows)]
pub fn disown(socket: OwnedSocket) -> SOCKET {
    use std::os::windows::io::IntoRawSocket;
    socket.into_raw_socket() as SOCKET
}

#[cfg(windows)]
pub fn empty_address() -> SOCKADDR_STORAGE {
    SOCKADDR_STORAGE::default()
}

#[cfg(windows)]
pub fn ignore_udp_reset(socket: SOCKET) {
    use std::ptr;
    let reset = 0_i32;
    let mut written = 0;
    unsafe {
        WSAIoctl(socket, SIO_UDP_CONNRESET, (&raw const reset).cast(), 4,
                ptr::null_mut(), 0, &mut written, ptr::null_mut(), None);
    }
}

#[cfg(windows)]
pub fn prioritize_input() {
    use windows_sys::Win32::System::Threading::{
        GetCurrentThread, SetThreadPriority, THREAD_PRIORITY_ABOVE_NORMAL,
    };
    unsafe { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL) };
}

