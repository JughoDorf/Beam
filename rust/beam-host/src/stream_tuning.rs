use std::{
    cell::OnceCell,
    ffi::c_void,
    ptr, slice,
    sync::{Arc, Condvar, Mutex},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use windows_sys::{
    Win32::{
        Foundation::{ERROR_SUCCESS, FreeLibrary, HANDLE, HMODULE},
        NetworkManagement::WiFi::{
            WLAN_INTERFACE_INFO, WLAN_INTERFACE_INFO_LIST, WLAN_INTF_OPCODE,
            wlan_interface_state_connected, wlan_intf_opcode_media_streaming_mode,
        },
        System::{
            LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
            Threading::{GetCurrentThread, SetThreadPriority, THREAD_PRIORITY_BELOW_NORMAL},
        },
    },
    core::GUID,
};

type ExportAddress = unsafe extern "system" fn() -> isize;
type Open = unsafe extern "system" fn(u32, *const c_void, *mut u32, *mut HANDLE) -> u32;
type Close = unsafe extern "system" fn(HANDLE, *const c_void) -> u32;
type Enum =
    unsafe extern "system" fn(HANDLE, *const c_void, *mut *mut WLAN_INTERFACE_INFO_LIST) -> u32;
type Set = unsafe extern "system" fn(
    HANDLE,
    *const GUID,
    WLAN_INTF_OPCODE,
    u32,
    *const c_void,
    *const c_void,
) -> u32;
type Free = unsafe extern "system" fn(*const c_void);
type Active = extern "C" fn() -> bool;
type Refresh = extern "C" fn();
type WifiEnabled = extern "C" fn(u32);

const FIRST_FRAME_GRACE: Duration = Duration::from_secs(2);

struct Module(HMODULE);

impl Drop for Module {
    fn drop(&mut self) {
        unsafe { FreeLibrary(self.0) };
    }
}

struct WifiApi {
    _module: Module,
    open: Open,
    close: Close,
    enumerate: Enum,
    set: Set,
    free: Free,
}

impl WifiApi {
    fn load() -> Option<Self> {
        const DLL: &[u16] = &[119, 108, 97, 110, 97, 112, 105, 46, 100, 108, 108, 0];
        let raw =
            unsafe { LoadLibraryExW(DLL.as_ptr(), ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32) };
        if raw.is_null() {
            return None;
        }
        let module = Module(raw);
        // The exact signatures come from the native WLAN API. Load it
        // optionally because the WLAN feature can be absent on Windows Server.
        let (open, close, enumerate, set, free) = unsafe {
            (
                std::mem::transmute::<ExportAddress, Open>(GetProcAddress(
                    raw,
                    c"WlanOpenHandle".as_ptr().cast(),
                )?),
                std::mem::transmute::<ExportAddress, Close>(GetProcAddress(
                    raw,
                    c"WlanCloseHandle".as_ptr().cast(),
                )?),
                std::mem::transmute::<ExportAddress, Enum>(GetProcAddress(
                    raw,
                    c"WlanEnumInterfaces".as_ptr().cast(),
                )?),
                std::mem::transmute::<ExportAddress, Set>(GetProcAddress(
                    raw,
                    c"WlanSetInterface".as_ptr().cast(),
                )?),
                std::mem::transmute::<ExportAddress, Free>(GetProcAddress(
                    raw,
                    c"WlanFreeMemory".as_ptr().cast(),
                )?),
            )
        };
        Some(Self {
            _module: module,
            open,
            close,
            enumerate,
            set,
            free,
        })
    }

    fn enable(&self, report: WifiEnabled) -> Option<WifiLease<'_>> {
        let mut handle = ptr::null_mut();
        let mut version = 0;
        if unsafe { (self.open)(2, ptr::null(), &mut version, &mut handle) } != ERROR_SUCCESS
            || handle.is_null()
        {
            return None;
        }
        let lease = WifiLease { api: self, handle };
        let mut list = ptr::null_mut();
        if unsafe { (self.enumerate)(handle, ptr::null(), &mut list) } != ERROR_SUCCESS
            || list.is_null()
        {
            return None;
        }
        let count = unsafe { (*list).dwNumberOfItems } as usize;
        if count > isize::MAX as usize / size_of::<WLAN_INTERFACE_INFO>() {
            unsafe { (self.free)(list.cast()) };
            return None;
        }
        // The API returns a flexible array with dwNumberOfItems elements.
        let items = unsafe {
            slice::from_raw_parts(
                ptr::addr_of!((*list).InterfaceInfo).cast::<WLAN_INTERFACE_INFO>(),
                count,
            )
        };
        let enabled = 1i32;
        let mut applied = false;
        for (index, interface) in items.iter().enumerate() {
            if interface.isState == wlan_interface_state_connected
                && unsafe {
                    (self.set)(
                        handle,
                        &interface.InterfaceGuid,
                        wlan_intf_opcode_media_streaming_mode,
                        size_of_val(&enabled) as u32,
                        ptr::from_ref(&enabled).cast(),
                        ptr::null(),
                    )
                } == ERROR_SUCCESS
            {
                applied = true;
                report(index as u32);
            }
        }
        unsafe { (self.free)(list.cast()) };
        applied.then_some(lease)
    }
}

struct WifiLease<'a> {
    api: &'a WifiApi,
    handle: HANDLE,
}

impl Drop for WifiLease<'_> {
    fn drop(&mut self) {
        unsafe { (self.api.close)(self.handle, ptr::null()) };
    }
}

#[derive(Default)]
struct State {
    changed: bool,
    frame_sent: bool,
    stopped: bool,
}

#[derive(Default)]
struct Signal {
    state: Mutex<State>,
    wake: Condvar,
}

impl Signal {
    fn wait(&self, deadline: Option<Instant>) -> Option<bool> {
        let mut state = self.state.lock().unwrap();
        while !state.changed && !state.stopped {
            state = if let Some(deadline) = deadline {
                let Some(wait) = deadline.checked_duration_since(Instant::now()) else {
                    break;
                };
                self.wake.wait_timeout(state, wait).unwrap().0
            } else {
                self.wake.wait(state).unwrap()
            };
        }
        if state.stopped {
            return None;
        }
        state.changed = false;
        Some(std::mem::take(&mut state.frame_sent))
    }

    fn notify(&self, frame_sent: bool) {
        {
            let mut state = self.state.lock().unwrap();
            state.changed = true;
            state.frame_sent |= frame_sent;
        }
        self.wake.notify_one();
    }

    fn stop(&self) {
        self.state.lock().unwrap().stopped = true;
        self.wake.notify_one();
    }

    fn stopped(&self) -> bool {
        self.state.lock().unwrap().stopped
    }
}

fn maintain<T>(
    signal: &Signal,
    active: impl Fn() -> bool,
    first_frame_grace: Duration,
    mut wifi: impl FnMut() -> Option<T>,
    mut refresh: impl FnMut(),
) {
    let mut applied = false;
    let mut lease = None;
    let mut refresh_at = None;
    while let Some(frame_sent) = signal.wait(refresh_at) {
        if !active() {
            drop(lease.take());
            applied = false;
            refresh_at = None;
        } else if !applied && !signal.stopped() {
            lease = wifi();
            if !signal.stopped() && active() {
                applied = true;
                refresh_at = Some(Instant::now() + first_frame_grace);
            } else {
                drop(lease.take());
            }
        }
        // The first frame needs the graphics driver. Avoid a slow profile
        // refresh on that path, with a fallback for a still-active stalled stream.
        if refresh_at.is_some_and(|due| frame_sent || Instant::now() >= due)
            && !signal.stopped()
            && active()
        {
            refresh_at = None;
            refresh();
        }
    }
}

pub struct Tuning {
    signal: Arc<Signal>,
    worker: Option<JoinHandle<()>>,
}

impl Drop for Tuning {
    fn drop(&mut self) {
        self.signal.stop();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_stream_tuning_create(
    active: Active,
    refresh: Refresh,
    report: WifiEnabled,
) -> *mut Tuning {
    let signal = Arc::new(Signal::default());
    let wake = Arc::clone(&signal);
    let result = thread::Builder::new()
        .name("beam-windows-stream-tuning".into())
        .spawn(move || {
            unsafe { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) };
            let api = OnceCell::new();
            maintain(
                &wake,
                || active(),
                FIRST_FRAME_GRACE,
                || {
                    api.get_or_init(WifiApi::load)
                        .as_ref()
                        .and_then(|api| api.enable(report))
                },
                || refresh(),
            );
        });
    match result {
        Ok(worker) => Box::into_raw(Box::new(Tuning {
            signal,
            worker: Some(worker),
        })),
        Err(_) => ptr::null_mut(),
    }
}

/// The host keeps this handle alive until every session worker has joined.
#[unsafe(no_mangle)]
extern "C" fn beam_stream_tuning_notify(tuning: &Tuning, frame_sent: bool) {
    tuning.signal.notify(frame_sent);
}

/// # Safety
/// The handle must come from a successful beam_stream_tuning_create.
/// Callers must stop all notifications before joining the thread.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_stream_tuning_free(tuning: *mut Tuning) {
    drop(unsafe { Box::from_raw(tuning) });
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        sync::{
            atomic::{AtomicBool, Ordering},
            mpsc::{self, Sender},
        },
        time::Duration,
    };

    const LIMIT: Duration = Duration::from_secs(3);

    struct Lease(Sender<&'static str>);

    impl Drop for Lease {
        fn drop(&mut self) {
            let _ = self.0.send("release");
        }
    }

    #[test]
    fn session_updates_do_not_wait_for_driver_refresh_and_wifi_releases_once() {
        let signal = Signal::default();
        let active = AtomicBool::new(true);
        let (events, received) = mpsc::channel();
        let (finish_refresh, refresh_wait) = mpsc::channel();
        thread::scope(|scope| {
            let wake = &signal;
            let state = &active;
            let worker = scope.spawn(move || {
                maintain(
                    wake,
                    || state.load(Ordering::Relaxed),
                    Duration::from_secs(10),
                    || {
                        events.send("wifi").unwrap();
                        Some(Lease(events.clone()))
                    },
                    || {
                        events.send("refresh").unwrap();
                        refresh_wait.recv_timeout(LIMIT).unwrap();
                    },
                );
            });
            signal.notify(false);
            let wifi = received.recv_timeout(LIMIT);
            let early = received.try_recv();
            signal.notify(true);
            let refreshed = received.recv_timeout(LIMIT);
            // Two notifications can arrive while the driver is still working.
            signal.notify(false);
            active.store(false, Ordering::Relaxed);
            signal.notify(false);
            finish_refresh.send(()).unwrap();
            let released = received.recv_timeout(LIMIT);
            signal.stop();
            worker.join().unwrap();
            assert_eq!(wifi.unwrap(), "wifi");
            assert!(
                early.is_err(),
                "driver refresh started before the first frame"
            );
            assert_eq!(refreshed.unwrap(), "refresh");
            assert_eq!(released.unwrap(), "release");
            assert!(received.try_recv().is_err());
        });
    }

    #[test]
    fn shutting_down_during_wifi_setup_releases_handle_without_refresh() {
        let signal = Signal::default();
        let (events, received) = mpsc::channel();
        let (finish_wifi, wifi_wait) = mpsc::channel();
        thread::scope(|scope| {
            let wake = &signal;
            let worker = scope.spawn(move || {
                maintain(
                    wake,
                    || true,
                    FIRST_FRAME_GRACE,
                    || {
                        events.send("wifi").unwrap();
                        wifi_wait.recv_timeout(LIMIT).unwrap();
                        Some(Lease(events.clone()))
                    },
                    || events.send("refresh").unwrap(),
                );
            });
            signal.notify(false);
            let wifi = received.recv_timeout(LIMIT);
            signal.stop();
            finish_wifi.send(()).unwrap();
            worker.join().unwrap();
            assert_eq!(wifi.unwrap(), "wifi");
            assert_eq!(received.recv_timeout(LIMIT).unwrap(), "release");
            assert!(received.try_recv().is_err());
        });
    }

    #[test]
    fn active_stream_without_frames_still_refreshes_at_the_deadline() {
        let signal = Signal::default();
        let (events, received) = mpsc::channel();
        thread::scope(|scope| {
            let worker = scope.spawn(|| {
                maintain(
                    &signal,
                    || true,
                    Duration::from_millis(5),
                    || None::<()>,
                    || events.send("refresh").unwrap(),
                );
            });
            signal.notify(false);
            let result = received.recv_timeout(LIMIT);
            signal.stop();
            worker.join().unwrap();
            assert_eq!(result.unwrap(), "refresh");
        });
    }
}
