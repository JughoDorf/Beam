use std::{
    ffi::c_void,
    ptr::NonNull,
    sync::{Arc, Condvar, Mutex},
    thread::{self, JoinHandle},
    time::Duration,
};

#[repr(C)]
struct Operations {
    read: unsafe extern "C" fn(*mut c_void) -> u8,
    set: unsafe extern "C" fn(*mut c_void, bool) -> bool,
}

#[derive(Clone, Copy)]
struct Display {
    context: NonNull<c_void>,
    read: unsafe extern "C" fn(*mut c_void) -> u8,
    set: unsafe extern "C" fn(*mut c_void, bool) -> bool,
}

// The caller keeps the platform context alive through finish. Only the worker
// accesses it until finish joins that worker and restores the original state.
unsafe impl Send for Display {}

#[derive(Default)]
struct Cancellation {
    stopped: Mutex<bool>,
    wake: Condvar,
}

impl Cancellation {
    fn stopped(&self) -> bool {
        *self.stopped.lock().expect("HDR cancellation")
    }

    fn stop(&self) {
        *self.stopped.lock().expect("HDR cancellation") = true;
        self.wake.notify_all();
    }

    fn wait(&self, delay: Duration) -> bool {
        let stopped = self.stopped.lock().expect("HDR cancellation");
        let (stopped, _) = self
            .wake
            .wait_timeout_while(stopped, delay, |stopped| !*stopped)
            .expect("HDR cancellation");
        *stopped
    }
}

struct Task {
    display: Display,
    cancellation: Arc<Cancellation>,
    worker: JoinHandle<Option<bool>>,
}

fn apply(
    display: Display,
    cancellation: &Cancellation,
    automatic: bool,
    requested: bool,
) -> Option<bool> {
    let mut retries = [200, 400, 800, 1600].into_iter();
    let original = loop {
        if cancellation.stopped() {
            return None;
        }
        match unsafe { (display.read)(display.context.as_ptr()) } {
            2 => break false,
            3 => break true,
            0 => {
                if cancellation.wait(Duration::from_millis(retries.next()?)) {
                    return None;
                }
            }
            _ => return None,
        }
    };
    if cancellation.stopped() {
        return None;
    }
    let set = |enabled| unsafe { (display.set)(display.context.as_ptr(), enabled) };
    let mut current = original;
    // Reset an already-enabled screen when the Windows display mode changes.
    if current && set(false) {
        current = false;
    }
    let wanted = if automatic { requested } else { original };
    if wanted && !current && !cancellation.stopped() && set(true) {
        current = true;
    }
    (current != original).then_some(original)
}

#[unsafe(no_mangle)]
extern "C" fn beam_app_hdr_start(
    context: NonNull<c_void>,
    operations: &Operations,
    automatic: bool,
    requested: bool,
) -> *mut Task {
    let display = Display {
        context,
        read: operations.read,
        set: operations.set,
    };
    let cancellation = Arc::new(Cancellation::default());
    let stop = Arc::clone(&cancellation);
    let Ok(worker) = thread::Builder::new()
        .name("Beam HDR".into())
        .spawn(move || apply(display, &stop, automatic, requested))
    else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Task {
        display,
        cancellation,
        worker,
    }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_app_hdr_cancel(task: *const Task) {
    if let Some(task) = unsafe { task.as_ref() } {
        task.cancellation.stop();
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_app_hdr_finish(task: *mut Task) {
    if task.is_null() {
        return;
    }
    let task = unsafe { Box::from_raw(task) };
    task.cancellation.stop();
    if let Ok(Some(original)) = task.worker.join() {
        unsafe { (task.display.set)(task.display.context.as_ptr(), original) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{collections::VecDeque, sync::mpsc};

    struct Monitor {
        status: mpsc::Sender<()>,
        read: u8,
        resume_read: Option<mpsc::Receiver<()>>,
        writes: Vec<bool>,
        results: VecDeque<bool>,
    }

    unsafe extern "C" fn read(context: *mut c_void) -> u8 {
        let monitor = unsafe { &*context.cast::<Monitor>() };
        let _ = monitor.status.send(());
        if let Some(resume) = &monitor.resume_read {
            let _ = resume.recv_timeout(Duration::from_secs(3));
        }
        monitor.read
    }

    unsafe extern "C" fn set(context: *mut c_void, value: bool) -> bool {
        let monitor = unsafe { &mut *context.cast::<Monitor>() };
        monitor.writes.push(value);
        monitor.results.pop_front().unwrap_or(true)
    }

    const OPS: Operations = Operations { read, set };

    #[test]
    fn stop_cancels_the_wait_for_a_monitor() {
        let (status, wait) = mpsc::channel();
        let mut monitor = Monitor {
            status,
            read: 0,
            resume_read: None,
            writes: Vec::new(),
            results: VecDeque::new(),
        };
        let task = beam_app_hdr_start(NonNull::from(&mut monitor).cast(), &OPS, true, true);
        assert!(!task.is_null());
        wait.recv_timeout(Duration::from_secs(2)).unwrap();
        unsafe { beam_app_hdr_finish(task) };
        assert!(monitor.writes.is_empty());
        assert!(wait.try_recv().is_err());
    }

    #[test]
    fn a_read_already_in_progress_cannot_apply_hdr_after_cancellation() {
        let (status, wait) = mpsc::channel();
        let (resume, resume_read) = mpsc::channel();
        let mut monitor = Monitor {
            status,
            read: 2,
            resume_read: Some(resume_read),
            writes: Vec::new(),
            results: VecDeque::new(),
        };
        let task = beam_app_hdr_start(NonNull::from(&mut monitor).cast(), &OPS, true, true);
        assert!(!task.is_null());
        wait.recv_timeout(Duration::from_secs(2)).unwrap();
        unsafe { beam_app_hdr_cancel(task) };
        resume.send(()).unwrap();
        unsafe { beam_app_hdr_finish(task) };
        assert!(monitor.writes.is_empty());
    }

    #[test]
    fn restores_the_measured_state_when_a_toggle_partially_succeeds() {
        let (status, _) = mpsc::channel();
        let mut monitor = Monitor {
            status,
            read: 3,
            resume_read: None,
            writes: Vec::new(),
            results: VecDeque::from([true, false]),
        };
        let display = Display {
            context: NonNull::from(&mut monitor).cast(),
            read,
            set,
        };
        let cancellation = Arc::new(Cancellation::default());
        let original = apply(display, &cancellation, false, false);
        assert_eq!(original, Some(true));
        let task = Box::into_raw(Box::new(Task {
            display,
            cancellation,
            worker: thread::spawn(move || original),
        }));
        unsafe { beam_app_hdr_finish(task) };
        assert_eq!(monitor.writes, [false, true, true]);
    }
}
