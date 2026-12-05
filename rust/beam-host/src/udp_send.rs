use std::{mem::MaybeUninit, ptr, slice};
use windows_sys::Win32::Networking::WinSock::{
    AF_INET, AF_INET6, CMSGHDR, IN_PKTINFO, IN6_PKTINFO, IP_PKTINFO, IPPROTO_IP, IPPROTO_IPV6,
    IPPROTO_UDP, IPV6_PKTINFO, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_INET, SOCKET, SOCKET_ERROR,
    UDP_SEND_MSG_SIZE, WSABUF, WSAEAFNOSUPPORT, WSAEINVAL, WSAGetLastError, WSAMSG, WSASendMsg,
};

const MAX_PACKETS: usize = 64;

#[repr(C)]
pub(crate) struct Payload {
    pub(crate) buffer: *const u8,
    pub(crate) size: usize,
}

#[repr(C)]
pub struct DatagramBatch {
    pub(crate) headers: *const u8,
    pub(crate) header_size: usize,
    pub(crate) payloads: *const Payload,
    pub(crate) payload_count: usize,
    pub(crate) payload_size: usize,
    pub(crate) offset: usize,
    pub(crate) count: usize,
}

impl DatagramBatch {
    fn gather(
        &self,
        payloads: &[Payload],
        buffers: &mut [MaybeUninit<WSABUF>; 2 * MAX_PACKETS],
    ) -> Option<(u32, u32)> {
        if !(1..=MAX_PACKETS).contains(&self.count) || self.payload_size == 0 {
            return None;
        }
        let has_headers = !self.headers.is_null();
        if has_headers != (self.header_size != 0) {
            return None;
        }
        let segment_size = u16::try_from(self.payload_size.checked_add(self.header_size)?).ok()?;
        let mut skip = self.offset.checked_mul(self.payload_size)?;
        let mut remaining = self.count * self.payload_size;
        let mut header_offset = self.offset.checked_mul(self.header_size)?;
        header_offset.checked_add(self.count * self.header_size)?;
        let mut used = 0;
        let mut push = |buffer: *const u8, size: usize| {
            buffers.get_mut(used)?.write(WSABUF {
                len: size as u32,
                buf: buffer.cast_mut(),
            });
            used += 1;
            Some(())
        };

        for payload in payloads {
            if skip >= payload.size {
                skip -= payload.size;
                continue;
            }
            if payload.buffer.is_null() {
                return None;
            }
            let size = remaining.min(payload.size - skip);
            let start = payload.buffer.wrapping_add(skip);
            if has_headers {
                // A prefix precedes each full shard, even across FEC buffer boundaries.
                if size % self.payload_size != 0 {
                    return None;
                }
                for offset in (0..size).step_by(self.payload_size) {
                    push(self.headers.wrapping_add(header_offset), self.header_size)?;
                    push(start.wrapping_add(offset), self.payload_size)?;
                    header_offset += self.header_size;
                }
            } else {
                push(start, size)?;
            }
            remaining -= size;
            if remaining == 0 {
                return Some((used as u32, u32::from(segment_size)));
            }
            skip = 0;
        }
        None
    }
}

#[repr(C)]
struct ControlMessage<T> {
    header: CMSGHDR,
    data: T,
}

impl<T> ControlMessage<T> {
    fn new(level: i32, kind: i32, data: T) -> Self {
        Self {
            header: CMSGHDR {
                cmsg_len: size_of::<CMSGHDR>() + size_of::<T>(),
                cmsg_level: level,
                cmsg_type: kind,
            },
            data,
        }
    }
}

#[repr(C)]
struct SendControl<T> {
    source: ControlMessage<T>,
    segment: ControlMessage<u32>,
}

unsafe fn send<T>(
    socket: SOCKET,
    mut message: WSAMSG,
    source: ControlMessage<T>,
    segment: Option<u32>,
) -> i32 {
    let mut control = SendControl {
        source,
        segment: ControlMessage::new(IPPROTO_UDP, UDP_SEND_MSG_SIZE, segment.unwrap_or(0)),
    };
    message.Control = WSABUF {
        len: if segment.is_some() {
            size_of_val(&control)
        } else {
            size_of_val(&control.source)
        } as u32,
        buf: ptr::from_mut(&mut control).cast(),
    };
    let mut sent = 0;
    // The calls are synchronous. The native socket and borrowed buffers stay
    // owned by the caller and are used only during this invocation.
    if unsafe { WSASendMsg(socket, &message, 0, &mut sent, ptr::null_mut(), None) } == SOCKET_ERROR
    {
        unsafe { WSAGetLastError() }
    } else {
        0
    }
}

/// # Safety
/// The addresses, batch, payload descriptors and referenced byte ranges must
/// be valid for this synchronous send. `target` must be writable. The socket
/// must remain open and belong to the caller. A nonzero result is a Winsock
/// error, so the caller can use its existing per-packet fallback.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_udp_send(
    socket: SOCKET,
    target: *mut SOCKADDR_INET,
    source: *const SOCKADDR_INET,
    batch: &DatagramBatch,
) -> i32 {
    let target_length = match unsafe { (*target).si_family } {
        AF_INET => size_of::<SOCKADDR_IN>(),
        AF_INET6 => size_of::<SOCKADDR_IN6>(),
        _ => return WSAEAFNOSUPPORT,
    };
    if !(1..=MAX_PACKETS).contains(&batch.payload_count) || batch.payloads.is_null() {
        return WSAEINVAL;
    }
    let payloads = unsafe { slice::from_raw_parts(batch.payloads, batch.payload_count) };
    let mut buffers = [MaybeUninit::uninit(); 2 * MAX_PACKETS];
    let Some((used, segment_size)) = batch.gather(payloads, &mut buffers) else {
        return WSAEINVAL;
    };
    let message = WSAMSG {
        name: target.cast(),
        namelen: target_length as i32,
        lpBuffers: buffers.as_mut_ptr().cast(),
        dwBufferCount: used,
        ..WSAMSG::default()
    };
    let segment = (batch.count > 1).then_some(segment_size);
    unsafe {
        match (*source).si_family {
            AF_INET => {
                let info = IN_PKTINFO {
                    ipi_addr: (*source).Ipv4.sin_addr,
                    ipi_ifindex: 0,
                };
                send(
                    socket,
                    message,
                    ControlMessage::new(IPPROTO_IP, IP_PKTINFO, info),
                    segment,
                )
            }
            AF_INET6 => {
                let info = IN6_PKTINFO {
                    ipi6_addr: (*source).Ipv6.sin6_addr,
                    ipi6_ifindex: 0,
                };
                send(
                    socket,
                    message,
                    ControlMessage::new(IPPROTO_IPV6, IPV6_PKTINFO, info),
                    segment,
                )
            }
            _ => WSAEAFNOSUPPORT,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        net::{SocketAddr, UdpSocket},
        os::windows::io::AsRawSocket,
        time::Duration,
    };
    use windows_sys::Win32::Networking::WinSock::{IN_ADDR, IN_ADDR_0, IN6_ADDR, IN6_ADDR_0};

    fn address(value: SocketAddr) -> SOCKADDR_INET {
        match value {
            SocketAddr::V4(value) => SOCKADDR_INET {
                Ipv4: SOCKADDR_IN {
                    sin_family: AF_INET,
                    sin_port: value.port().to_be(),
                    sin_addr: IN_ADDR {
                        S_un: IN_ADDR_0 {
                            S_addr: u32::from_ne_bytes(value.ip().octets()),
                        },
                    },
                    ..SOCKADDR_IN::default()
                },
            },
            SocketAddr::V6(value) => SOCKADDR_INET {
                Ipv6: SOCKADDR_IN6 {
                    sin6_family: AF_INET6,
                    sin6_port: value.port().to_be(),
                    sin6_addr: IN6_ADDR {
                        u: IN6_ADDR_0 {
                            Byte: value.ip().octets(),
                        },
                    },
                    ..SOCKADDR_IN6::default()
                },
            },
        }
    }

    fn exercise_socket(loopback: &str) {
        let sender = UdpSocket::bind(loopback).unwrap();
        let receiver = UdpSocket::bind(loopback).unwrap();
        receiver
            .set_read_timeout(Some(Duration::from_secs(1)))
            .unwrap();
        let source = address(sender.local_addr().unwrap());
        let mut target = address(receiver.local_addr().unwrap());
        let socket = sender.as_raw_socket() as SOCKET;
        let left = b"00001111";
        let right = b"22223333";
        let payloads = [
            Payload {
                buffer: left.as_ptr(),
                size: left.len(),
            },
            Payload {
                buffer: right.as_ptr(),
                size: right.len(),
            },
        ];

        for (headers, header_size, expected) in [
            (ptr::null(), 0, [b"1111".as_slice(), b"2222", b"3333"]),
            (
                b"abcd".as_ptr(),
                1,
                [b"b1111".as_slice(), b"c2222", b"d3333"],
            ),
        ] {
            let mut batch = DatagramBatch {
                headers,
                header_size,
                payloads: payloads.as_ptr(),
                payload_count: payloads.len(),
                payload_size: 4,
                offset: 1,
                count: 3,
            };
            let mut buffers = [MaybeUninit::uninit(); 2 * MAX_PACKETS];
            let (used, segment) = batch.gather(&payloads, &mut buffers).unwrap();
            assert_eq!(segment as usize, 4 + header_size);
            assert_eq!(used, if header_size == 0 { 2 } else { 6 });

            let result = unsafe { beam_udp_send(socket, &mut target, &source, &batch) };
            println!("{loopback}, prefix {header_size}: batch Winsock result {result}");
            if result != 0 {
                batch.count = 1;
                for offset in 1..=3 {
                    batch.offset = offset;
                    assert_eq!(
                        unsafe { beam_udp_send(socket, &mut target, &source, &batch) },
                        0
                    );
                }
            }

            let mut buffer = [0; 16];
            for packet in expected {
                let (size, from) = receiver.recv_from(&mut buffer).unwrap();
                assert_eq!(from, sender.local_addr().unwrap());
                assert_eq!(&buffer[..size], packet);
            }

            batch.offset = 4;
            batch.count = 1;
            assert_eq!(
                unsafe { beam_udp_send(socket, &mut target, &source, &batch) },
                WSAEINVAL
            );
        }
    }

    #[test]
    fn ipv4_udp_preserves_shards_and_encryption_prefixes() {
        exercise_socket("127.0.0.1:0");
    }

    #[test]
    fn ipv6_udp_preserves_shards_and_encryption_prefixes() {
        exercise_socket("[::1]:0");
    }
}
