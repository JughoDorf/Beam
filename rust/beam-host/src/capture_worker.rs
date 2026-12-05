use crate::capture_lifecycle::{READY, REOPENING, STOPPED};
use std::{
    ffi::c_void,
    thread,
    time::{Duration, Instant},
};

const LEASE_TIMEOUT: Duration = Duration::from_secs(5);
const OPEN_TIMEOUT: Duration = Duration::from_secs(5);
const STOP_POLL: Duration = Duration::from_millis(20);
const OPEN_RETRY: Duration = Duration::from_millis(200);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
enum Exit {
    Stopped = 0,
    LeasesTimedOut = 1,
    OpenTimedOut = 2,
}

#[repr(C)]
struct Callbacks {
    running: unsafe extern "C" fn(*mut c_void) -> bool,
    open_initial: unsafe extern "C" fn(*mut c_void) -> bool,
    publish: unsafe extern "C" fn(*mut c_void, u8),
    capture_until_reopen: unsafe extern "C" fn(*mut c_void) -> bool,
    clear_frames: unsafe extern "C" fn(*mut c_void),
    drain_leases: unsafe extern "C" fn(*mut c_void) -> bool,
    select_source: unsafe extern "C" fn(*mut c_void) -> bool,
    open_source: unsafe extern "C" fn(*mut c_void) -> bool,
}

struct Worker<'a> {
    context: *mut c_void,
    callbacks: &'a Callbacks,
}

impl Worker<'_> {
    fn running(&self) -> bool {
        unsafe { (self.callbacks.running)(self.context) }
    }

    fn publish(&self, phase: u8) {
        unsafe { (self.callbacks.publish)(self.context, phase) };
    }

    fn run(&self, now: impl Fn() -> Instant, pause: impl Fn(Duration)) -> Exit {
        let result = self.capture(&now, &pause);
        self.publish(STOPPED);
        result
    }

    fn capture(&self, now: &impl Fn() -> Instant, pause: &impl Fn(Duration)) -> Exit {
        if !self.running() || !unsafe { (self.callbacks.open_initial)(self.context) } {
            return Exit::Stopped;
        }
        while self.running() {
            self.publish(READY);
            if !unsafe { (self.callbacks.capture_until_reopen)(self.context) } || !self.running() {
                return Exit::Stopped;
            }
            if let Err(exit) = self.reopen(now, pause) {
                return exit;
            }
        }
        Exit::Stopped
    }

    fn reopen(&self, now: &impl Fn() -> Instant, pause: &impl Fn(Duration)) -> Result<(), Exit> {
        self.publish(REOPENING);
        unsafe { (self.callbacks.clear_frames)(self.context) };

        let deadline = now() + LEASE_TIMEOUT;
        while self.running() {
            if unsafe { (self.callbacks.drain_leases)(self.context) } {
                break;
            }
            let remaining = deadline.saturating_duration_since(now());
            if remaining.is_zero() {
                return Err(Exit::LeasesTimedOut);
            }
            pause(remaining.min(STOP_POLL));
        }

        let deadline = now() + OPEN_TIMEOUT;
        while self.running() {
            if now() >= deadline {
                return Err(Exit::OpenTimedOut);
            }
            // The native selector releases its old display before
            // enumerating. A missing fixed monitor ends this capture.
            if !unsafe { (self.callbacks.select_source)(self.context) } {
                return Err(Exit::Stopped);
            }
            for _ in 0..2 {
                if !self.running() {
                    return Err(Exit::Stopped);
                }
                if now() >= deadline {
                    return Err(Exit::OpenTimedOut);
                }
                if unsafe { (self.callbacks.open_source)(self.context) } {
                    return Ok(());
                }
                let retry = (now() + OPEN_RETRY).min(deadline);
                while self.running() {
                    let remaining = retry.saturating_duration_since(now());
                    if remaining.is_zero() {
                        break;
                    }
                    pause(remaining.min(STOP_POLL));
                }
            }
        }
        Err(Exit::Stopped)
    }
}

/// Runs on the source's native capture thread. The context remains valid
/// through STOPPED, including if opening the initial source fails.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_worker_run(context: *mut c_void, callbacks: &Callbacks) -> u8 {
    Worker { context, callbacks }.run(Instant::now, thread::sleep) as u8
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cell::Cell, ptr};

    struct Driver<'a> {
        clock: &'a Cell<u64>,
        phases: Vec<u8>,
        clear_calls: usize,
        captures: usize,
        selections: usize,
        attempts: usize,
        leases_until: u64,
        open_at_attempt: usize,
        stop_at: u64,
        has_monitor: bool,
    }

    impl<'a> Driver<'a> {
        fn new(clock: &'a Cell<u64>) -> Self {
            Self {
                clock,
                phases: Vec::new(),
                clear_calls: 0,
                captures: 0,
                selections: 0,
                attempts: 0,
                leases_until: 0,
                open_at_attempt: 1,
                stop_at: u64::MAX,
                has_monitor: true,
            }
        }

        fn run(&mut self) -> Exit {
            let clock = self.clock;
            let origin = Instant::now();
            Worker {
                context: ptr::from_mut(self).cast(),
                callbacks: &CALLBACKS,
            }
            .run(
                || origin + Duration::from_millis(clock.get()),
                |duration| clock.set(clock.get() + duration.as_millis() as u64),
            )
        }
    }

    unsafe fn driver<'a>(context: *mut c_void) -> &'a mut Driver<'a> {
        unsafe { &mut *context.cast::<Driver<'a>>() }
    }

    unsafe extern "C" fn running(context: *mut c_void) -> bool {
        let driver = unsafe { driver(context) };
        driver.clock.get() < driver.stop_at
    }

    unsafe extern "C" fn open_initial(_: *mut c_void) -> bool {
        true
    }

    unsafe extern "C" fn publish(context: *mut c_void, phase: u8) {
        unsafe { driver(context) }.phases.push(phase);
    }

    unsafe extern "C" fn capture(context: *mut c_void) -> bool {
        let driver = unsafe { driver(context) };
        driver.captures += 1;
        driver.captures == 1
    }

    unsafe extern "C" fn clear_frames(context: *mut c_void) {
        unsafe { driver(context) }.clear_calls += 1;
    }

    unsafe extern "C" fn drain_leases(context: *mut c_void) -> bool {
        let driver = unsafe { driver(context) };
        driver.clock.get() >= driver.leases_until
    }

    unsafe extern "C" fn select_source(context: *mut c_void) -> bool {
        let driver = unsafe { driver(context) };
        driver.selections += 1;
        driver.has_monitor
    }

    unsafe extern "C" fn open_source(context: *mut c_void) -> bool {
        let driver = unsafe { driver(context) };
        driver.attempts += 1;
        driver.attempts >= driver.open_at_attempt
    }

    const CALLBACKS: Callbacks = Callbacks {
        running,
        open_initial,
        publish,
        capture_until_reopen: capture,
        clear_frames,
        drain_leases,
        select_source,
        open_source,
    };

    #[test]
    fn waits_for_old_frames_retries_the_open_and_publishes_the_new_source() {
        let clock = Cell::new(0);
        let mut driver = Driver::new(&clock);
        driver.leases_until = 40;
        driver.open_at_attempt = 3;
        assert_eq!(driver.run(), Exit::Stopped);
        assert_eq!(driver.phases, [READY, REOPENING, READY, STOPPED]);
        assert_eq!(
            (driver.clear_calls, driver.selections, driver.attempts),
            (1, 2, 3)
        );
        assert_eq!(clock.get(), 440);
    }

    #[test]
    fn stops_during_a_retry_or_when_the_fixed_monitor_disappears() {
        let clock = Cell::new(0);
        let mut driver = Driver::new(&clock);
        driver.open_at_attempt = 2;
        driver.stop_at = 40;
        assert_eq!(driver.run(), Exit::Stopped);
        assert_eq!(driver.phases, [READY, REOPENING, STOPPED]);
        assert_eq!(driver.attempts, 1);
        assert_eq!(clock.get(), 40);

        clock.set(0);
        let mut driver = Driver::new(&clock);
        driver.has_monitor = false;
        assert_eq!(driver.run(), Exit::Stopped);
        assert_eq!(driver.phases, [READY, REOPENING, STOPPED]);
        assert_eq!((driver.selections, driver.attempts), (1, 0));
    }

    #[test]
    fn stalled_leases_and_unavailable_devices_have_bounded_recovery() {
        let clock = Cell::new(0);
        let mut driver = Driver::new(&clock);
        driver.leases_until = u64::MAX;
        assert_eq!(driver.run(), Exit::LeasesTimedOut);
        assert_eq!(driver.phases, [READY, REOPENING, STOPPED]);
        assert_eq!(clock.get(), 5_000);
        assert_eq!(driver.selections, 0);

        clock.set(0);
        let mut driver = Driver::new(&clock);
        driver.open_at_attempt = usize::MAX;
        assert_eq!(driver.run(), Exit::OpenTimedOut);
        assert_eq!(driver.phases, [READY, REOPENING, STOPPED]);
        assert_eq!(clock.get(), 5_000);
        assert_eq!(driver.attempts, 25);
    }
}
