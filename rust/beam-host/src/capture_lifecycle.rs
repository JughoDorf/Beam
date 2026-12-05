use std::{
    sync::{
        Condvar, Mutex,
        atomic::{AtomicU8, Ordering},
    },
    time::Duration,
};

const OPENING: u8 = 0;
pub(super) const READY: u8 = 1;
pub(super) const REOPENING: u8 = 2;
pub(super) const STOPPED: u8 = 3;

pub struct CaptureLifecycle {
    phase: AtomicU8,
    lock: Mutex<()>,
    changed: Condvar,
}

impl CaptureLifecycle {
    fn new() -> Self {
        Self {
            phase: AtomicU8::new(OPENING),
            lock: Mutex::new(()),
            changed: Condvar::new(),
        }
    }

    fn phase(&self) -> u8 {
        self.phase.load(Ordering::Acquire)
    }

    fn publish(&self, phase: u8) {
        if phase > STOPPED {
            return;
        }
        {
            // Synchronize with the waiter before publishing the predicate.
            let _guard = self.lock.lock().expect("capture lifecycle");
            self.phase.store(phase, Ordering::Release);
        }
        if matches!(phase, READY | STOPPED) {
            self.changed.notify_all();
        }
    }

    fn wait(&self, timeout: Duration) -> u8 {
        let phase = self.phase();
        if matches!(phase, READY | STOPPED) {
            return phase;
        }
        let guard = self.lock.lock().expect("capture lifecycle");
        let (_guard, _) = self
            .changed
            .wait_timeout_while(guard, timeout, |_| {
                matches!(self.phase(), OPENING | REOPENING)
            })
            .expect("capture lifecycle");
        self.phase()
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_lifecycle_create() -> *mut CaptureLifecycle {
    Box::into_raw(Box::new(CaptureLifecycle::new()))
}

/// # Safety
/// The handle must come from `beam_capture_lifecycle_create`. Stop all readers
/// and writers before freeing it.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_lifecycle_free(lifecycle: *mut CaptureLifecycle) {
    drop(unsafe { Box::from_raw(lifecycle) });
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_lifecycle_publish(lifecycle: &CaptureLifecycle, phase: u8) {
    lifecycle.publish(phase);
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_lifecycle_phase(lifecycle: &CaptureLifecycle) -> u8 {
    lifecycle.phase()
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_lifecycle_wait(lifecycle: &CaptureLifecycle, timeout_ms: u32) -> u8 {
    lifecycle.wait(Duration::from_millis(timeout_ms.into()))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{sync::Barrier, thread};

    #[test]
    fn all_capture_waiters_wake_on_ready_and_stop() {
        let lifecycle = CaptureLifecycle::new();
        let timeout = Duration::from_secs(2);
        for (initial, next) in [(OPENING, READY), (REOPENING, READY), (REOPENING, STOPPED)] {
            lifecycle.publish(initial);
            assert_eq!(lifecycle.wait(Duration::ZERO), initial);
            let started = Barrier::new(5);
            thread::scope(|scope| {
                for _ in 0..4 {
                    let started = &started;
                    let lifecycle = &lifecycle;
                    scope.spawn(move || {
                        started.wait();
                        assert_eq!(lifecycle.wait(timeout), next);
                    });
                }
                started.wait();
                lifecycle.publish(next);
            });
            assert_eq!(lifecycle.wait(Duration::ZERO), next);
        }
    }
}
