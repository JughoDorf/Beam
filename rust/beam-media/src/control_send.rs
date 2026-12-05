use std::{
    ffi::c_void,
    ptr::{self, NonNull},
    slice,
    sync::atomic::{AtomicBool, Ordering},
    thread,
    time::{Duration, Instant},
};

use super::{control_cipher, control_v2, media_receive};
use crate::socket::WSAGetLastError;

const RELIABLE: u32 = 1;
const SEND_BUDGET: Duration = Duration::from_millis(10);
const RETRY_DELAY: Duration = Duration::from_millis(1);

// Matches ENet's packet ABI. The Windows build also checks the offsets in C.
#[repr(C)]
struct Packet {
    reference_count: usize,
    flags: u32,
    data: *mut u8,
    length: usize,
    free_callback: Option<unsafe extern "C" fn(*mut Packet)>,
    user_data: *mut c_void,
}

#[repr(C)]
struct Config {
    cipher: *mut c_void,
    encrypted: bool,
    sunshine: bool,
}

unsafe extern "C" {
    fn enet_packet_create(data: *const c_void, length: usize, flags: u32) -> *mut Packet;
    fn enet_packet_destroy(packet: *mut Packet);
    fn beam_control_send_config() -> Config;
    fn beam_control_send_lock();
    fn beam_control_send_unlock();
    fn beam_control_queue_packet(packet: *mut Packet, channel: u8) -> i32;
    fn beam_control_service_send() -> i32;
    fn beam_control_send_pending(packet: *mut Packet) -> bool;
    fn beam_control_report_send_delay();
}

fn service_send() -> i32 {
    let result = unsafe { beam_control_service_send() };
    if result < 0 && media_receive::is_route_error(unsafe { WSAGetLastError() }) {
        // ENet owns the packet and retries reliable commands in order.
        // Requeuing here could duplicate a key transition after a short outage.
        return 0;
    }
    result
}

struct Lock;

impl Lock {
    fn acquire() -> Self {
        unsafe { beam_control_send_lock() };
        Self
    }
}

impl Drop for Lock {
    fn drop(&mut self) {
        unsafe { beam_control_send_unlock() };
    }
}

struct OwnedPacket(NonNull<Packet>);

impl Drop for OwnedPacket {
    fn drop(&mut self) {
        unsafe { enet_packet_destroy(self.0.as_ptr()) };
    }
}

unsafe extern "C" fn mark_freed(packet: *mut Packet) {
    // The sender unregisters this callback under the same lock before returning.
    let freed = unsafe { &*(*packet).user_data.cast::<AtomicBool>() };
    freed.store(true, Ordering::Relaxed);
}

unsafe fn write_plain(dst: *mut u8, kind: u16, payload: *const u8, len: usize) {
    unsafe {
        ptr::copy_nonoverlapping(kind.to_le_bytes().as_ptr(), dst, 2);
        if len != 0 {
            ptr::copy_nonoverlapping(payload, dst.add(2), len);
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_send_enet(
    kind: i16,
    len: i16,
    payload: *const u8,
    channel: u8,
    flags: u32,
    more: bool,
) -> bool {
    let Ok(len) = usize::try_from(len) else {
        return false;
    };
    if len != 0 && payload.is_null() {
        return false;
    }
    // The session config outlives its senders. Only the classic GFE path
    // forces all traffic to be reliable and to use channel zero.
    let config = unsafe { beam_control_send_config() };
    let (channel, flags) = if config.sunshine {
        (channel, flags)
    } else {
        (0, RELIABLE)
    };
    let header = if config.encrypted {
        control_v2::PREFIX + control_v2::INNER_HEADER
    } else {
        2
    };
    let size = header + len;
    let Some(packet) = NonNull::new(unsafe { enet_packet_create(ptr::null(), size, flags) }) else {
        return false;
    };
    let owned = OwnedPacket(packet);
    let packet = packet.as_ptr();
    let dst = unsafe { (*packet).data };
    if dst.is_null() {
        return false;
    }
    if !config.encrypted {
        unsafe { write_plain(dst, kind as u16, payload, len) };
    }

    let mut lock = Lock::acquire();
    if config.encrypted {
        // The native send lock protects the only mutable access to the
        // session cipher and its sequence.
        let Some(cipher) = (unsafe { config.cipher.cast::<control_cipher::Cipher>().as_mut() })
        else {
            return false;
        };
        let payload = if len == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(payload, len) }
        };
        if !unsafe { cipher.seal(kind as u16, payload, dst, size) } {
            return false;
        }
    }
    if unsafe { beam_control_queue_packet(packet, channel) } < 0 {
        return false;
    }
    std::mem::forget(owned); // ENet owns the successfully queued packet.
    if more {
        return true;
    }
    if flags & RELIABLE == 0 {
        return service_send() >= 0;
    }

    let freed = AtomicBool::new(false);
    unsafe {
        (*packet).user_data = (&raw const freed).cast_mut().cast();
        (*packet).free_callback = Some(mark_freed);
    }
    let pending = || !freed.load(Ordering::Relaxed) && unsafe { beam_control_send_pending(packet) };
    let mut result = service_send();
    if result >= 0 && pending() {
        let deadline = Instant::now() + SEND_BUDGET;
        while result >= 0 && pending() {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                unsafe { beam_control_report_send_delay() };
                break;
            }
            drop(lock);
            thread::sleep(remaining.min(RETRY_DELAY));
            lock = Lock::acquire();
            result = service_send();
        }
    }
    if !freed.load(Ordering::Relaxed) {
        unsafe {
            (*packet).free_callback = None;
            (*packet).user_data = ptr::null_mut();
        }
    }
    result >= 0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unencrypted_enet_header_remains_two_bytes_without_a_length() {
        let payload = [77, 80];
        let mut wire = [0; 4];
        unsafe { write_plain(wire.as_mut_ptr(), 0x1234, payload.as_ptr(), payload.len()) };
        assert_eq!(wire, [0x34, 0x12, 77, 80]);
        unsafe { write_plain(wire.as_mut_ptr(), 0x5678, ptr::null(), 0) };
        assert_eq!(&wire[..2], &[0x78, 0x56]);
    }
}
