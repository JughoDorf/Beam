use std::{
    io, ptr, slice,
    sync::mpsc,
    thread::{self, JoinHandle},
    time::Duration,
};

use tokio::sync::watch;
use windows_sys::Win32::{
    Foundation::{GlobalFree, HGLOBAL, HWND, LPARAM, LRESULT, WPARAM},
    System::{
        DataExchange::{
            AddClipboardFormatListener, CloseClipboard, EmptyClipboard, GetClipboardData,
            GetClipboardSequenceNumber, IsClipboardFormatAvailable, OpenClipboard,
            RemoveClipboardFormatListener, SetClipboardData,
        },
        LibraryLoader::GetModuleHandleW,
        Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalSize, GlobalUnlock},
    },
    UI::WindowsAndMessaging::*,
};
use windows_sys::w;

use super::{
    Action, Echo, Hash, Inbox, Job, LIMIT, Mode, Notice, Reply, hash, normalize, valid_text,
};

const MODE_CHANGED: u32 = WM_APP + 1;
const REMOTE_REPLY: u32 = WM_APP + 2;
const CF_UNICODETEXT: u32 = 13;
const OPEN_RETRIES: usize = 5;
const RETRY_DELAY: Duration = Duration::from_millis(15);
const CLASS: *const u16 = w!("BeamSessionClipboard");

pub(super) struct Listener {
    hwnd: usize,
    thread: Option<JoinHandle<()>>,
}

impl Listener {
    pub fn start(
        jobs: watch::Sender<Option<Job>>,
        inbox: Inbox,
        notice: Notice,
    ) -> io::Result<Self> {
        Self::open(Context {
            jobs,
            inbox,
            notice,
            mode: Mode::Off,
            serial: 0,
            echo: Echo::default(),
            in_flight: None,
            local: None,
            #[cfg(test)]
            test_clipboard: None,
        })
    }

    fn open(context: Context) -> io::Result<Self> {
        let (ready, result) = mpsc::sync_channel(1);
        let thread = thread::Builder::new()
            .name("Beam Win32 clipboard".into())
            .spawn(move || {
                // Box keeps the address stable for the entire message loop.
                let mut context = Box::new(context);
                let window = open_window(&mut context);
                let hwnd = match window {
                    Ok(hwnd) => hwnd,
                    Err(error) => {
                        let _ = ready.send(Err(error));
                        return;
                    }
                };
                if ready.send(Ok(hwnd as usize)).is_ok() {
                    let mut message = MSG::default();
                    while unsafe { GetMessageW(&mut message, ptr::null_mut(), 0, 0) } > 0 {
                        unsafe { DispatchMessageW(&message) };
                    }
                }
                unsafe {
                    RemoveClipboardFormatListener(hwnd);
                    DestroyWindow(hwnd);
                    UnregisterClassW(CLASS, GetModuleHandleW(ptr::null()));
                }
            })?;
        match result.recv() {
            Ok(Ok(hwnd)) => Ok(Self {
                hwnd,
                thread: Some(thread),
            }),
            failure => {
                let _ = thread.join();
                match failure {
                    Ok(Err(error)) => Err(error),
                    _ => Err(io::Error::other("Clipboard message loop did not start")),
                }
            }
        }
    }

    pub fn handle(&self) -> usize {
        self.hwnd
    }

    pub fn set_mode(&self, mode: Mode) {
        let value = match mode {
            Mode::Off => 0,
            Mode::Foreground => 1,
            Mode::Background => 2,
        };
        unsafe { PostMessageW(self.hwnd as HWND, MODE_CHANGED, value, 0) };
    }
}

impl Drop for Listener {
    fn drop(&mut self) {
        unsafe { PostMessageW(self.hwnd as HWND, WM_CLOSE, 0, 0) };
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

pub(super) fn notify_reply(hwnd: usize) {
    unsafe { PostMessageW(hwnd as HWND, REMOTE_REPLY, 0, 0) };
}

fn open_window(context: &mut Context) -> io::Result<HWND> {
    unsafe {
        let instance = GetModuleHandleW(ptr::null());
        let class = WNDCLASSW {
            lpfnWndProc: Some(window_proc),
            hInstance: instance,
            lpszClassName: CLASS,
            ..Default::default()
        };
        if RegisterClassW(&class) == 0 {
            return Err(io::Error::last_os_error());
        }
        let window = CreateWindowExW(
            0,
            CLASS,
            CLASS,
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            ptr::null_mut(),
            instance,
            ptr::from_mut(context).cast(),
        );
        if window.is_null() || AddClipboardFormatListener(window) == 0 {
            let error = io::Error::last_os_error();
            if !window.is_null() {
                DestroyWindow(window);
            }
            UnregisterClassW(CLASS, instance);
            return Err(error);
        }
        Ok(window)
    }
}

unsafe extern "system" fn window_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    if message == WM_NCCREATE {
        let create = lparam as *const CREATESTRUCTW;
        if let Some(create) = unsafe { create.as_ref() } {
            unsafe { SetWindowLongPtrW(hwnd, GWLP_USERDATA, create.lpCreateParams as isize) };
        }
    }
    let pointer = unsafe { GetWindowLongPtrW(hwnd, GWLP_USERDATA) } as *mut Context;
    if let Some(context) = unsafe { pointer.as_mut() } {
        match message {
            WM_CLIPBOARDUPDATE => {
                context.local_changed(hwnd);
                return 0;
            }
            MODE_CHANGED => {
                let mode = match wparam {
                    1 => Mode::Foreground,
                    2 => Mode::Background,
                    _ => Mode::Off,
                };
                context.mode_changed(hwnd, mode);
                return 0;
            }
            REMOTE_REPLY => {
                context.apply_reply(hwnd);
                return 0;
            }
            WM_CLOSE | WM_DESTROY => {
                unsafe { PostQuitMessage(0) };
                return 0;
            }
            WM_NCDESTROY => {
                unsafe { SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0) };
            }
            _ => {}
        }
    }
    unsafe { DefWindowProcW(hwnd, message, wparam, lparam) }
}

struct Context {
    mode: Mode,
    jobs: watch::Sender<Option<Job>>,
    inbox: Inbox,
    notice: Notice,
    serial: u64,
    echo: Echo,
    in_flight: Option<Hash>,
    local: Option<(u32, Hash)>,
    #[cfg(test)]
    test_clipboard: Option<TestClipboard>,
}

#[cfg(test)]
type TestClipboard = std::sync::Arc<std::sync::Mutex<(u32, String)>>;

impl Context {
    fn sequence(&self) -> u32 {
        #[cfg(test)]
        if let Some(clipboard) = &self.test_clipboard {
            return clipboard.lock().unwrap().0;
        }
        unsafe { GetClipboardSequenceNumber() }
    }

    fn read(&self, hwnd: HWND) -> Option<(u32, String)> {
        #[cfg(test)]
        if let Some(clipboard) = &self.test_clipboard {
            let (sequence, text) = &*clipboard.lock().unwrap();
            return valid_text(text).then(|| (*sequence, text.clone()));
        }
        read_text(hwnd)
    }

    fn write(&self, hwnd: HWND, sequence: u32, text: &str) -> bool {
        #[cfg(test)]
        if let Some(clipboard) = &self.test_clipboard {
            let mut state = clipboard.lock().unwrap();
            if sequence != state.0 {
                return false;
            }
            *state = (sequence.wrapping_add(1), text.to_owned());
            return true;
        }
        write_text(hwnd, sequence, text)
    }

    fn mode_changed(&mut self, hwnd: HWND, mode: Mode) {
        let previous = std::mem::replace(&mut self.mode, mode);
        if previous == mode {
            return;
        }
        self.in_flight = None;
        self.serial = self.serial.wrapping_add(1);
        self.jobs.send_replace(None);
        if mode == Mode::Foreground {
            self.local_changed(hwnd);
        } else if previous == Mode::Foreground && mode == Mode::Background {
            self.queue(Action::Pull {
                sequence: self.sequence(),
            });
        }
    }

    fn local_changed(&mut self, hwnd: HWND) {
        if self.mode != Mode::Foreground {
            return;
        }
        let Some((sequence, text)) = self.read(hwnd) else {
            return;
        };
        let fingerprint = hash(&text);
        self.local = Some((sequence, fingerprint));
        if self.in_flight != Some(fingerprint) && self.echo.should_send(fingerprint) {
            self.in_flight = Some(fingerprint);
            self.queue(Action::Push(text.into()));
        }
    }

    fn queue(&mut self, action: Action) {
        self.serial = self.serial.wrapping_add(1);
        self.jobs.send_replace(Some(Job {
            serial: self.serial,
            action,
        }));
    }

    fn post_notice(&self, success: bool) {
        *self
            .notice
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(success);
    }

    fn apply_reply(&mut self, hwnd: HWND) {
        let result = self
            .inbox
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .take();
        let Some((serial, result)) = result else {
            return;
        };
        if serial != self.serial {
            return;
        }
        self.in_flight = None;
        match result {
            Reply::Written(fingerprint) => {
                self.echo.last_sent = Some(fingerprint);
                self.post_notice(true);
            }
            Reply::Failed => self.post_notice(false),
            Reply::Text { sequence, text } if self.mode == Mode::Background => {
                if sequence != self.sequence() {
                    return;
                }
                let fingerprint = hash(&text);
                let same = self.local == Some((sequence, fingerprint));
                if same || self.write(hwnd, sequence, &text) {
                    self.echo.received(fingerprint);
                    self.local = Some((self.sequence(), fingerprint));
                    if !same {
                        self.post_notice(true);
                    }
                } else if sequence == self.sequence() {
                    self.post_notice(false);
                }
            }
            _ => {}
        }
    }
}

struct Clipboard;

impl Clipboard {
    fn open(hwnd: HWND) -> Option<Self> {
        for attempt in 0..=OPEN_RETRIES {
            if unsafe { OpenClipboard(hwnd) } != 0 {
                return Some(Self);
            }
            if attempt < OPEN_RETRIES {
                thread::sleep(RETRY_DELAY);
            }
        }
        None
    }
}

impl Drop for Clipboard {
    fn drop(&mut self) {
        unsafe { CloseClipboard() };
    }
}

fn read_text(hwnd: HWND) -> Option<(u32, String)> {
    let _clipboard = Clipboard::open(hwnd)?;
    unsafe {
        if IsClipboardFormatAvailable(CF_UNICODETEXT) == 0 {
            return None;
        }
        let handle = GetClipboardData(CF_UNICODETEXT);
        if handle.is_null() {
            return None;
        }
        let units = (GlobalSize(handle) / size_of::<u16>()).min(LIMIT + 1);
        if units == 0 {
            return None;
        }
        let pointer = GlobalLock(handle).cast::<u16>();
        if pointer.is_null() {
            return None;
        }
        let text = decode(slice::from_raw_parts(pointer, units));
        GlobalUnlock(handle);
        Some((GetClipboardSequenceNumber(), text?))
    }
}

fn decode(units: &[u16]) -> Option<String> {
    let end = units.iter().position(|&unit| unit == 0)?;
    let text = normalize(&String::from_utf16(&units[..end]).ok()?);
    valid_text(&text).then_some(text)
}

fn encode(text: &str) -> Vec<u16> {
    let windows_text = text.replace('\n', "\r\n");
    windows_text.encode_utf16().chain([0]).collect()
}

struct ClipboardMemory(HGLOBAL);

impl Drop for ClipboardMemory {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { GlobalFree(self.0) };
        }
    }
}

fn write_text(hwnd: HWND, sequence: u32, text: &str) -> bool {
    let text = encode(text);
    unsafe {
        let mut memory = ClipboardMemory(GlobalAlloc(GMEM_MOVEABLE, text.len() * size_of::<u16>()));
        if memory.0.is_null() {
            return false;
        }
        let pointer = GlobalLock(memory.0).cast::<u16>();
        if pointer.is_null() {
            return false;
        }
        ptr::copy_nonoverlapping(text.as_ptr(), pointer, text.len());
        GlobalUnlock(memory.0);
        let Some(_clipboard) = Clipboard::open(hwnd) else {
            return false;
        };
        if sequence != GetClipboardSequenceNumber() || EmptyClipboard() == 0 {
            return false;
        }
        if SetClipboardData(CF_UNICODETEXT, memory.0).is_null() {
            return false;
        }
        // Windows owns the memory after a successful SetClipboardData.
        memory.0 = ptr::null_mut();
        true
    }
}

#[cfg(test)]
mod tests {
    use std::time::Instant;

    use super::*;

    #[test]
    fn unicode_clipboard_round_trips_cyrillic_surrogates_and_windows_newlines() {
        let text = "Привет, Beam!\nСтрока 🐈";
        let units = encode(text);
        assert!(units.ends_with(&[0]));
        assert!(units.windows(2).any(|units| units == [13, 10]));
        assert_eq!(decode(&units).as_deref(), Some(text));
        assert_eq!(decode(&units[..units.len() - 1]), None);
        assert_eq!(decode(&[0xD800, 0]), None);
    }

    #[test]
    fn message_window_delivers_clipboard_updates_and_drops_stale_replies() {
        let (send, jobs) = watch::channel(None);
        let inbox = Inbox::default();
        let data = TestClipboard::default();
        let listener = Listener::open(Context {
            jobs: send,
            inbox: inbox.clone(),
            notice: Notice::default(),
            mode: Mode::Off,
            serial: 0,
            echo: Echo::default(),
            in_flight: None,
            local: None,
            test_clipboard: Some(data.clone()),
        })
        .unwrap();
        // The text was copied before Beam received focus. No clipboard update
        // is needed to trigger the initial upload.
        *data.lock().unwrap() = (1, "Клиент\nВторая строка".into());
        listener.set_mode(Mode::Foreground);
        until(
            || matches!(&*jobs.borrow(), Some(Job { action: Action::Push(text), .. }) if &**text == "Клиент\nВторая строка"),
        );

        *data.lock().unwrap() = (2, "Скопировано во время сеанса".into());
        unsafe { PostMessageW(listener.handle() as HWND, WM_CLIPBOARDUPDATE, 0, 0) };
        until(
            || matches!(&*jobs.borrow(), Some(Job { action: Action::Push(text), .. }) if &**text == "Скопировано во время сеанса"),
        );
        listener.set_mode(Mode::Background);
        let (serial, sequence) = pull(&jobs);
        *inbox.lock().unwrap() = Some((
            serial,
            Reply::Text {
                sequence,
                text: "Сервер".into(),
            },
        ));
        notify_reply(listener.handle());
        until(|| data.lock().unwrap().1 == "Сервер");
        listener.set_mode(Mode::Foreground);
        until(|| jobs.borrow().is_none());
        thread::sleep(Duration::from_millis(40));
        assert!(jobs.borrow().is_none(), "remote text echoed back");

        listener.set_mode(Mode::Background);
        let (serial, sequence) = pull(&jobs);
        *data.lock().unwrap() = (sequence + 1, "Новый локальный текст".into());
        *inbox.lock().unwrap() = Some((
            serial,
            Reply::Text {
                sequence,
                text: "Устаревший ответ".into(),
            },
        ));
        notify_reply(listener.handle());
        listener.set_mode(Mode::Foreground);
        until(
            || matches!(&*jobs.borrow(), Some(Job { action: Action::Push(text), .. }) if &**text == "Новый локальный текст"),
        );
    }

    fn pull(jobs: &watch::Receiver<Option<Job>>) -> (u64, u32) {
        until(|| {
            matches!(
                &*jobs.borrow(),
                Some(Job {
                    action: Action::Pull { .. },
                    ..
                })
            )
        });
        match &*jobs.borrow() {
            Some(Job {
                serial,
                action: Action::Pull { sequence },
            }) => (*serial, *sequence),
            _ => panic!("missing clipboard read job"),
        }
    }
    fn until(mut predicate: impl FnMut() -> bool) {
        let start = Instant::now();
        while !predicate() {
            assert!(
                start.elapsed() < Duration::from_secs(3),
                "clipboard event timed out"
            );
            thread::sleep(Duration::from_millis(10));
        }
    }
}
