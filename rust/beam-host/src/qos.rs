use std::{
    ffi::c_void,
    ptr,
    sync::{LazyLock, Mutex},
};
use windows_sys::Win32::{
    Foundation::{
        ERROR_INVALID_PARAMETER, ERROR_PROC_NOT_FOUND, FreeLibrary, GetLastError, HANDLE, HMODULE,
    },
    NetworkManagement::QoS::{
        QOS_NON_ADAPTIVE_FLOW, QOS_TRAFFIC_TYPE, QOS_VERSION, QOSTrafficTypeAudioVideo,
        QOSTrafficTypeVoice,
    },
    Networking::WinSock::{
        AF_INET, AF_INET6, SOCKADDR, SOCKADDR_IN, SOCKADDR_IN6, SOCKET, WSAGetLastError, connect,
    },
    System::LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
};

type ExportAddress = unsafe extern "system" fn() -> isize;
type Create = unsafe extern "system" fn(*const QOS_VERSION, *mut HANDLE) -> i32;
type Close = unsafe extern "system" fn(HANDLE) -> i32;
type Add = unsafe extern "system" fn(
    HANDLE,
    SOCKET,
    *const SOCKADDR,
    QOS_TRAFFIC_TYPE,
    u32,
    *mut u32,
) -> i32;
type Remove = unsafe extern "system" fn(HANDLE, SOCKET, u32, u32) -> i32;

struct Module(usize);

impl Drop for Module {
    fn drop(&mut self) {
        unsafe { FreeLibrary(self.0 as HMODULE) };
    }
}

struct Qwave {
    _module: Module,
    handle: usize,
    close: Close,
    add: Add,
    remove: Remove,
}

impl Qwave {
    fn load() -> Result<Self, u32> {
        const DLL: [u16; 10] = [113, 119, 97, 118, 101, 46, 100, 108, 108, 0];
        let raw =
            unsafe { LoadLibraryExW(DLL.as_ptr(), ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32) };
        if raw.is_null() {
            return Err(unsafe { GetLastError() });
        }
        let module = Module(raw as usize);
        let (create, close, add, remove) = unsafe {
            let create = GetProcAddress(raw, c"QOSCreateHandle".as_ptr().cast())
                .ok_or(ERROR_PROC_NOT_FOUND)?;
            let close = GetProcAddress(raw, c"QOSCloseHandle".as_ptr().cast())
                .ok_or(ERROR_PROC_NOT_FOUND)?;
            let add = GetProcAddress(raw, c"QOSAddSocketToFlow".as_ptr().cast())
                .ok_or(ERROR_PROC_NOT_FOUND)?;
            let remove = GetProcAddress(raw, c"QOSRemoveSocketFromFlow".as_ptr().cast())
                .ok_or(ERROR_PROC_NOT_FOUND)?;
            (
                std::mem::transmute::<ExportAddress, Create>(create),
                std::mem::transmute::<ExportAddress, Close>(close),
                std::mem::transmute::<ExportAddress, Add>(add),
                std::mem::transmute::<ExportAddress, Remove>(remove),
            )
        };
        let mut handle = ptr::null_mut();
        let version = QOS_VERSION {
            MajorVersion: 1,
            MinorVersion: 0,
        };
        if unsafe { create(&version, &mut handle) } == 0 {
            return Err(unsafe { GetLastError() });
        }
        Ok(Self {
            _module: module,
            handle: handle as usize,
            close,
            add,
            remove,
        })
    }
}

impl Drop for Qwave {
    fn drop(&mut self) {
        unsafe { (self.close)(self.handle as HANDLE) };
    }
}

static WAVE: LazyLock<Result<Qwave, u32>> = LazyLock::new(Qwave::load);
// Registering two flows can temporarily change the same shared dual-stack socket.
static REGISTER: Mutex<()> = Mutex::new(());

struct Flow {
    api: &'static Qwave,
    id: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct Status {
    error: u32,
    connect_error: i32,
    disconnect_error: i32,
    mapped: bool,
}

fn is_v4_mapped(octets: [u8; 16]) -> bool {
    octets[..12] == [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff]
}

/// The address contains an initialized native sockaddr of the provided length.
/// The caller owns the socket and stops the flow before closing it.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_qos_add(
    socket: SOCKET,
    address: *const SOCKADDR,
    length: i32,
    media: i32,
    status: &mut Status,
) -> *mut c_void {
    *status = Status::default();
    let traffic = match media {
        0 => QOSTrafficTypeVoice,
        1 => QOSTrafficTypeAudioVideo,
        _ => {
            status.error = ERROR_INVALID_PARAMETER;
            return ptr::null_mut();
        }
    };
    if address.is_null() || length < size_of::<u16>() as i32 {
        status.error = ERROR_INVALID_PARAMETER;
        return ptr::null_mut();
    }
    let mapped = match (unsafe { (*address).sa_family }, length as usize) {
        (AF_INET, size) if size == size_of::<SOCKADDR_IN>() => false,
        (AF_INET6, size) if size == size_of::<SOCKADDR_IN6>() => {
            is_v4_mapped(unsafe { (*address.cast::<SOCKADDR_IN6>()).sin6_addr.u.Byte })
        }
        _ => {
            status.error = ERROR_INVALID_PARAMETER;
            return ptr::null_mut();
        }
    };
    let api = match &*WAVE {
        Ok(api) => api,
        Err(error) => {
            status.error = *error;
            return ptr::null_mut();
        }
    };
    let _register = REGISTER.lock().unwrap();
    let mut target = address;
    if mapped {
        // qWAVE rejects a mapped address passed explicitly. A connected
        // socket can instead use its existing destination.
        if unsafe { connect(socket, address, length) } == 0 {
            target = ptr::null();
            status.mapped = true;
        } else {
            status.connect_error = unsafe { WSAGetLastError() };
        }
    }
    let mut id = 0;
    let added = unsafe {
        (api.add)(
            api.handle as HANDLE,
            socket,
            target,
            traffic,
            QOS_NON_ADAPTIVE_FLOW,
            &mut id,
        )
    } != 0;
    if !added {
        status.error = unsafe { GetLastError() };
    }
    if status.mapped {
        let empty = SOCKADDR_IN6 {
            sin6_family: AF_INET6,
            ..Default::default()
        };
        if unsafe { connect(socket, ptr::from_ref(&empty).cast(), length) } != 0 {
            status.disconnect_error = unsafe { WSAGetLastError() };
        }
    }
    if added {
        Box::into_raw(Box::new(Flow { api, id })).cast()
    } else {
        ptr::null_mut()
    }
}

/// Consumes the flow returned by beam_qos_add.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_qos_remove(flow: *mut c_void) -> u32 {
    if flow.is_null() {
        return ERROR_INVALID_PARAMETER;
    }
    let flow = unsafe { Box::from_raw(flow.cast::<Flow>()) };
    if unsafe { (flow.api.remove)(flow.api.handle as HANDLE, 0, flow.id, 0) } == 0 {
        unsafe { GetLastError() }
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn distinguishes_mapped_ipv4_addresses_from_native_ipv6() {
        assert!(is_v4_mapped([
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 127, 0, 0, 1
        ]));
        assert!(!is_v4_mapped([
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1
        ]));
    }
}
