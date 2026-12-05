use std::{
    ffi::c_void,
    mem,
    ptr::{self, NonNull},
    slice,
    sync::{Condvar, Mutex},
    thread,
};
use windows_sys::{
    Win32::{
        Foundation::{ERROR_SUCCESS, FreeLibrary, HANDLE, HMODULE},
        NetworkManagement::WiFi::{
            WLAN_INTERFACE_INFO, WLAN_INTERFACE_INFO_LIST, WLAN_INTF_OPCODE,
            wlan_interface_state_connected, wlan_intf_opcode_media_streaming_mode,
        },
        System::LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
    },
    core::GUID,
};

unsafe extern "system" {
    fn timeBeginPeriod(period: u32) -> u32;
    fn timeEndPeriod(period: u32) -> u32;
}

struct TimerResolution;

impl Drop for TimerResolution {
    fn drop(&mut self) {
        unsafe { timeEndPeriod(1) };
    }
}

static TIMER: Mutex<Option<TimerResolution>> = Mutex::new(None);
static WLAN: WlanWorker = WlanWorker::new();

struct WlanState {
    generation: u64,
    active: bool,
    running: bool,
}

struct WlanWorker {
    state: Mutex<WlanState>,
    changed: Condvar,
}

impl WlanWorker {
    const fn new() -> Self {
        Self {
            state: Mutex::new(WlanState {
                generation: 0,
                active: false,
                running: false,
            }),
            changed: Condvar::new(),
        }
    }

    fn request(&self) -> bool {
        let mut state = self.state.lock().expect("WLAN worker");
        if state.active {
            return false;
        }
        state.generation = state.generation.wrapping_add(1);
        state.active = true;
        let spawn = !state.running;
        state.running = true;
        self.changed.notify_one();
        spawn
    }

    fn cancel(&self) {
        self.state.lock().expect("WLAN worker").active = false;
        self.changed.notify_one();
    }

    fn run<T>(&self, configure: impl Fn(&dyn Fn() -> bool) -> Option<T>) {
        loop {
            let generation = {
                let mut state = self.state.lock().expect("WLAN worker");
                if !state.active {
                    state.running = false;
                    return;
                }
                state.generation
            };
            let lease = configure(&|| {
                let state = self.state.lock().expect("WLAN worker");
                state.active && state.generation == generation
            });
            let state = self.state.lock().expect("WLAN worker");
            // The driver can take seconds to respond. A new session does not
            // wait for it and never runs a second WLAN operation in parallel.
            drop(
                self.changed
                    .wait_while(state, |state| {
                        state.active && state.generation == generation
                    })
                    .expect("WLAN worker"),
            );
            drop(lease);
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_low_latency_enter() {
    let mut timer = TIMER.lock().expect("Beam timer resolution");
    if timer.is_none() && unsafe { timeBeginPeriod(1) } == 0 {
        *timer = Some(TimerResolution);
    }
    if WLAN.request()
        && thread::Builder::new()
            .name("Beam Wi-Fi tuning".into())
            .spawn(|| WLAN.run(WlanSession::configure))
            .is_err()
    {
        WLAN.state.lock().expect("WLAN worker").running = false;
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_low_latency_exit() {
    WLAN.cancel();
    let timer = TIMER.lock().expect("Beam timer resolution").take();
    drop(timer);
}

type Open = unsafe extern "system" fn(u32, *const c_void, *mut u32, *mut HANDLE) -> u32;
type Close = unsafe extern "system" fn(HANDLE, *const c_void) -> u32;
type EnumInterfaces =
    unsafe extern "system" fn(HANDLE, *const c_void, *mut *mut WLAN_INTERFACE_INFO_LIST) -> u32;
type FreeMemory = unsafe extern "system" fn(*const c_void);
type SetInterface = unsafe extern "system" fn(
    HANDLE,
    *const GUID,
    WLAN_INTF_OPCODE,
    u32,
    *const c_void,
    *const c_void,
) -> u32;

struct WlanLibrary(HMODULE);

impl WlanLibrary {
    fn load() -> Option<Self> {
        let name: Vec<u16> = "wlanapi.dll\0".encode_utf16().collect();
        let handle =
            unsafe { LoadLibraryExW(name.as_ptr(), ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32) };
        (!handle.is_null()).then(|| Self(handle))
    }
}

impl Drop for WlanLibrary {
    fn drop(&mut self) {
        unsafe { FreeLibrary(self.0) };
    }
}

struct WlanSession {
    handle: HANDLE,
    close: Close,
    _library: WlanLibrary,
}

impl WlanSession {
    fn configure(active: &dyn Fn() -> bool) -> Option<Self> {
        let library = WlanLibrary::load()?;
        macro_rules! import {
            ($name:literal, $ty:ty) => {
                unsafe {
                    let function = GetProcAddress(library.0, $name.as_ptr().cast())?;
                    mem::transmute::<unsafe extern "system" fn() -> isize, $ty>(function)
                }
            };
        }
        let open = import!(c"WlanOpenHandle", Open);
        let close = import!(c"WlanCloseHandle", Close);
        let interfaces = import!(c"WlanEnumInterfaces", EnumInterfaces);
        let free = import!(c"WlanFreeMemory", FreeMemory);
        let set = import!(c"WlanSetInterface", SetInterface);
        if !active() {
            return None;
        }
        let mut handle = ptr::null_mut();
        let mut version = 0;
        if unsafe { open(2, ptr::null(), &mut version, &mut handle) } != ERROR_SUCCESS {
            return None;
        }
        let session = Self {
            handle,
            close,
            _library: library,
        };
        if !active() {
            return None;
        }
        let mut list = ptr::null_mut();
        if unsafe { interfaces(session.handle, ptr::null(), &mut list) } != ERROR_SUCCESS {
            return None;
        }
        let list = NonNull::new(list)?;
        let count = unsafe { (*list.as_ptr()).dwNumberOfItems } as usize;
        // The WLAN API returns an array trailing the fixed header.
        let entries = unsafe {
            slice::from_raw_parts(
                ptr::addr_of!((*list.as_ptr()).InterfaceInfo).cast::<WLAN_INTERFACE_INFO>(),
                count,
            )
        };
        let enabled = 1_i32;
        for interface in entries {
            if !active() {
                break;
            }
            if interface.isState == wlan_interface_state_connected {
                unsafe {
                    set(
                        session.handle,
                        &interface.InterfaceGuid,
                        wlan_intf_opcode_media_streaming_mode,
                        size_of::<i32>() as u32,
                        (&raw const enabled).cast(),
                        ptr::null(),
                    );
                }
            }
        }
        unsafe { free(list.as_ptr().cast()) };
        active().then_some(session)
    }
}

impl Drop for WlanSession {
    fn drop(&mut self) {
        unsafe { (self.close)(self.handle, ptr::null()) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cell::Cell, sync::mpsc, time::Duration};

    #[test]
    fn a_stalled_driver_does_not_block_cancellation_or_start_a_second_worker() {
        let wifi = WlanWorker::new();
        let (driver_started, started) = mpsc::channel();
        let (release, driver_resume) = mpsc::channel();
        let wait = Duration::from_secs(2);
        assert!(wifi.request());
        thread::scope(|scope| {
            let worker = &wifi;
            scope.spawn(move || {
                let first = Cell::new(true);
                worker.run(|active| {
                    assert!(active());
                    driver_started.send(()).unwrap();
                    if first.replace(false) {
                        driver_resume.recv_timeout(wait).unwrap();
                        assert!(!active());
                    }
                    Some(())
                });
            });
            started.recv_timeout(wait).unwrap();
            wifi.cancel();
            assert!(!wifi.request());
            release.send(()).unwrap();
            started.recv_timeout(wait).unwrap();
            wifi.cancel();
        });
        assert!(!wifi.state.lock().unwrap().running);
    }
}
