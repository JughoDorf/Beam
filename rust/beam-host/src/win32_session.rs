use std::{
    ptr::{null, null_mut},
    sync::{
        Arc, Mutex, OnceLock,
        atomic::{AtomicBool, Ordering},
        mpsc::{self, Receiver, RecvTimeoutError},
    },
    thread::{self, JoinHandle},
    time::Duration,
};
use windows_sys::Win32::{
    Foundation::{GetLastError, HWND, LPARAM, LRESULT, WPARAM},
    System::{
        Console::{CTRL_CLOSE_EVENT, SetConsoleCtrlHandler},
        LibraryLoader::GetModuleHandleW,
        Threading::SetProcessShutdownParameters,
        WindowsProgramming::SHUTDOWN_NORETRY,
    },
    UI::WindowsAndMessaging::{
        CW_USEDEFAULT, CreateWindowExW, DefWindowProcW, DestroyWindow, DispatchMessageW,
        GetMessageW, IsWindow, MSG, PostMessageW, PostQuitMessage, RegisterClassW,
        TranslateMessage, UnregisterClassW, WM_CLOSE, WM_DESTROY, WM_ENDSESSION, WNDCLASSW,
    },
};

const CLASS: *const u16 = windows_sys::w!("SunshineSessionMonitorClass");
const TITLE: *const u16 = windows_sys::w!("Sunshine Session Monitor Window");

#[derive(Clone, Copy)]
#[repr(i32)]
enum Event {
    EndSession,
    CloseConsole,
    RegisterClassFailed,
    CreateWindowFailed,
    StartThreadFailed,
    ThreadTimeout,
    RegisterConsoleFailed,
}

type Notify = extern "C" fn(Event, i32);

// The executable has one supervisor. Its static callback has no per-instance
// context and stays valid until Windows finishes dispatching callbacks.
static NOTIFY: OnceLock<Notify> = OnceLock::new();
static ENDING_SESSION: AtomicBool = AtomicBool::new(false);

fn notify(event: Event, error: i32) {
    if let Some(callback) = NOTIFY.get() {
        callback(event, error);
    }
}

unsafe extern "system" fn window_proc(hwnd: HWND, message: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    match message {
        WM_ENDSESSION => {
            if w != 0 && !ENDING_SESSION.swap(true, Ordering::AcqRel) {
                notify(Event::EndSession, 0);
                ENDING_SESSION.store(false, Ordering::Release);
            }
            0
        }
        WM_DESTROY => {
            unsafe { PostQuitMessage(0) };
            0
        }
        _ => unsafe { DefWindowProcW(hwnd, message, w, l) },
    }
}

unsafe extern "system" fn console_handler(kind: u32) -> i32 {
    if kind == CTRL_CLOSE_EVENT {
        notify(Event::CloseConsole, 0);
        return 1;
    }
    0
}

#[derive(Default)]
struct WindowState {
    hwnd: usize,
    closing: bool,
}

fn window_loop(state: &Mutex<WindowState>) {
    let instance = unsafe { GetModuleHandleW(null()) };
    let window_class = WNDCLASSW {
        lpfnWndProc: Some(window_proc),
        hInstance: instance,
        lpszClassName: CLASS,
        ..Default::default()
    };
    if unsafe { RegisterClassW(&window_class) } == 0 {
        notify(Event::RegisterClassFailed, unsafe { GetLastError() } as i32);
        return;
    }
    let hwnd = unsafe {
        CreateWindowExW(
            0,
            CLASS,
            TITLE,
            0,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            null_mut(),
            null_mut(),
            instance,
            null(),
        )
    };
    if hwnd.is_null() {
        notify(Event::CreateWindowFailed, unsafe { GetLastError() } as i32);
    } else {
        let run = {
            let mut state = state.lock().expect("session window state");
            state.hwnd = hwnd as usize;
            !state.closing
        };
        if run {
            let mut message = MSG::default();
            while unsafe { GetMessageW(&mut message, null_mut(), 0, 0) } > 0 {
                unsafe {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        // The worker is also responsible for a window created after stop.
        if unsafe { IsWindow(hwnd) } != 0 {
            unsafe { DestroyWindow(hwnd) };
        }
        state.lock().expect("session window state").hwnd = 0;
    }
    unsafe { UnregisterClassW(CLASS, instance) };
}

struct Monitor {
    console_registered: bool,
    state: Arc<Mutex<WindowState>>,
    worker: Option<JoinHandle<()>>,
    finished: Receiver<()>,
}

impl Monitor {
    fn stop_console(&mut self) {
        if self.console_registered {
            unsafe { SetConsoleCtrlHandler(Some(console_handler), 0) };
            self.console_registered = false;
        }
    }
}

impl Drop for Monitor {
    fn drop(&mut self) {
        self.stop_console();
        let hwnd = {
            let mut state = self.state.lock().expect("session window state");
            state.closing = true;
            state.hwnd as HWND
        };
        if !hwnd.is_null() {
            unsafe { PostMessageW(hwnd, WM_CLOSE, 0, 0) };
        }

        if let Some(worker) = self.worker.take() {
            // Windows can terminate the process once the end-session callback
            // returns. The native callback waits for the process to finish, so
            // dropping the monitor in that path cannot join the callback.
            if ENDING_SESSION.load(Ordering::Acquire) {
                return;
            }
            if self.finished.recv_timeout(Duration::from_secs(1)) == Err(RecvTimeoutError::Timeout)
            {
                notify(Event::ThreadTimeout, 0);
            } else {
                let _ = worker.join();
            }
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_session_start(callback: Notify) -> *mut Monitor {
    NOTIFY.get_or_init(|| callback);
    unsafe { SetProcessShutdownParameters(0x100, SHUTDOWN_NORETRY) };
    let console_registered = unsafe { SetConsoleCtrlHandler(Some(console_handler), 1) } != 0;
    if !console_registered {
        notify(Event::RegisterConsoleFailed, unsafe { GetLastError() }
            as i32);
    }
    let state = Arc::new(Mutex::new(WindowState::default()));
    let worker_state = state.clone();
    let (done, finished) = mpsc::sync_channel(1);
    let worker = match thread::Builder::new()
        .name("Beam session monitor".into())
        .spawn(move || {
            window_loop(&worker_state);
            let _ = done.send(());
        }) {
        Ok(worker) => Some(worker),
        Err(error) => {
            notify(Event::StartThreadFailed, error.raw_os_error().unwrap_or(0));
            None
        }
    };
    Box::into_raw(Box::new(Monitor {
        console_registered,
        state,
        worker,
        finished,
    }))
}

/// The main server thread owns the monitor and serializes stop and free.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_session_stop_console(monitor: *mut Monitor) {
    if let Some(monitor) = unsafe { monitor.as_mut() } {
        monitor.stop_console();
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_session_free(monitor: *mut Monitor) {
    if !monitor.is_null() {
        drop(unsafe { Box::from_raw(monitor) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicU32;
    use windows_sys::Win32::System::Console::CTRL_C_EVENT;

    static EVENTS: AtomicU32 = AtomicU32::new(0);

    extern "C" fn record(event: Event, _: i32) {
        EVENTS.fetch_or(1 << (event as u32), Ordering::Relaxed);
    }

    #[test]
    fn notifies_on_confirmed_session_end_and_console_close() {
        assert!(NOTIFY.set(record).is_ok());
        assert_eq!(unsafe { window_proc(null_mut(), WM_ENDSESSION, 0, 0) }, 0);
        assert_eq!(unsafe { console_handler(CTRL_C_EVENT) }, 0);
        assert_eq!(EVENTS.load(Ordering::Relaxed), 0);
        assert_eq!(unsafe { window_proc(null_mut(), WM_ENDSESSION, 1, 0) }, 0);
        assert_eq!(unsafe { console_handler(CTRL_CLOSE_EVENT) }, 1);
        assert_eq!(EVENTS.load(Ordering::Relaxed), 3);
    }
}
