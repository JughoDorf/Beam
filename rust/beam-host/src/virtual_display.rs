use std::{
    ffi::c_void,
    sync::{Condvar, Mutex},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

const READY: i32 = 0;
const UNKNOWN: i32 = 1;
const FAILED: i32 = -1;
const WATCHDOG_FAILED: i32 = -3;
const REOPEN_DELAY: Duration = Duration::from_secs(3);

#[repr(C)]
#[derive(Default)]
struct Opened {
    handle: usize,
    watchdog_ms: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Operations {
    open: extern "C" fn(&mut Opened) -> i32,
    ping: extern "C" fn(usize) -> bool,
    close: extern "C" fn(usize),
}

struct Connection {
    raw: usize,
    operations: Operations,
    period: Duration,
    failures: u8,
}

impl Connection {
    fn ping(&mut self) -> bool {
        if (self.operations.ping)(self.raw) {
            self.failures = 0;
        } else {
            self.failures += 1;
        }
        self.failures < 4
    }
}

impl Drop for Connection {
    fn drop(&mut self) {
        (self.operations.close)(self.raw);
    }
}

struct State {
    status: i32,
    connection: Option<Connection>,
    worker: Option<JoinHandle<()>>,
    retry_at: Option<Instant>,
    stopping: bool,
}

struct Driver {
    state: Mutex<State>,
    wake: Condvar,
}

impl Driver {
    const fn new() -> Self {
        Self {
            state: Mutex::new(State {
                status: UNKNOWN,
                connection: None,
                worker: None,
                retry_at: None,
                stopping: false,
            }),
            wake: Condvar::new(),
        }
    }

    fn status(&self) -> i32 {
        self.state.lock().expect("virtual display driver").status
    }

    fn ensure(&'static self, operations: Operations) -> i32 {
        let mut state = self.state.lock().expect("virtual display driver");
        if state.stopping
            || state.connection.is_some()
            || state.retry_at.is_some_and(|until| until > Instant::now())
        {
            return state.status;
        }
        // A worker that discarded its connection never uses the lock again.
        drop(state.worker.take());
        let mut opened = Opened::default();
        let result = (operations.open)(&mut opened);
        state.status = result;
        if result != READY || opened.handle == 0 {
            if result == READY {
                state.status = FAILED;
            }
            state.retry_at = Some(Instant::now() + REOPEN_DELAY);
            return state.status;
        }
        let mut connection = Connection {
            raw: opened.handle,
            operations,
            period: Duration::from_millis(opened.watchdog_ms),
            failures: 0,
        };
        if opened.watchdog_ms != 0 {
            // Refresh the watchdog immediately before waiting for its interval.
            connection.ping();
            match thread::Builder::new()
                .name("Beam virtual display".into())
                .spawn(|| self.watch())
            {
                Ok(worker) => state.worker = Some(worker),
                Err(_) => {
                    state.status = WATCHDOG_FAILED;
                    state.retry_at = Some(Instant::now() + REOPEN_DELAY);
                    return state.status;
                }
            }
        }
        state.retry_at = None;
        state.connection = Some(connection);
        READY
    }

    fn watch(&self) {
        let mut state = self.state.lock().expect("virtual display driver");
        while let Some(period) = state
            .connection
            .as_ref()
            .map(|connection| connection.period)
        {
            let (next, _) = self
                .wake
                .wait_timeout_while(state, period, |state| !state.stopping)
                .expect("virtual display driver");
            state = next;
            let Some(connection) = &mut state.connection else {
                return;
            };
            if !connection.ping() {
                state.connection = None;
                state.status = WATCHDOG_FAILED;
                return;
            }
        }
    }

    fn with_handle(&self, action: impl FnOnce(usize) -> bool) -> bool {
        let state = self.state.lock().expect("virtual display driver");
        state
            .connection
            .as_ref()
            .is_some_and(|connection| action(connection.raw))
    }

    fn shutdown(&self) {
        let worker = {
            let mut state = self.state.lock().expect("virtual display driver");
            state.stopping = true;
            state.connection = None;
            state.status = UNKNOWN;
            self.wake.notify_all();
            state.worker.take()
        };
        if let Some(worker) = worker {
            let _ = worker.join();
        }
    }
}

static DRIVER: Driver = Driver::new();

#[unsafe(no_mangle)]
extern "C" fn beam_vdisplay_status() -> i32 {
    DRIVER.status()
}

#[unsafe(no_mangle)]
extern "C" fn beam_vdisplay_ensure(operations: &Operations) -> i32 {
    DRIVER.ensure(*operations)
}

#[unsafe(no_mangle)]
extern "C" fn beam_vdisplay_with_handle(
    context: *mut c_void,
    action: extern "C" fn(*mut c_void, usize) -> bool,
) -> bool {
    DRIVER.with_handle(|handle| action(context, handle))
}

#[unsafe(no_mangle)]
extern "C" fn beam_vdisplay_shutdown() {
    DRIVER.shutdown();
}

#[repr(C)]
#[derive(Clone, Copy)]
struct DisplayId {
    data1: u32,
    data2: u16,
    data3: u16,
    data4: [u8; 8],
}

#[repr(C)]
struct DisplayOperations {
    add: extern "C" fn(*mut c_void) -> bool,
    resolve: extern "C" fn(*mut c_void) -> bool,
    remove: extern "C" fn(&DisplayId),
}

struct DisplayLease {
    id: DisplayId,
    remove: extern "C" fn(&DisplayId),
}

impl Drop for DisplayLease {
    fn drop(&mut self) {
        (self.remove)(&self.id);
    }
}

fn acquire_display(
    id: DisplayId,
    operations: &DisplayOperations,
    context: *mut c_void,
    mut wait: impl FnMut(Duration),
) -> Option<DisplayLease> {
    if !(operations.add)(context) {
        return None;
    }
    let lease = DisplayLease {
        id,
        remove: operations.remove,
    };
    for delay_ms in [0, 20, 40, 80, 160, 320, 640] {
        if delay_ms != 0 {
            wait(Duration::from_millis(delay_ms));
        }
        if (operations.resolve)(context) {
            return Some(lease);
        }
    }
    // Drop removes the exact monitor before reporting failure to the launcher.
    None
}

#[unsafe(no_mangle)]
extern "C" fn beam_vdisplay_create(
    id: &DisplayId,
    operations: &DisplayOperations,
    context: *mut c_void,
) -> *mut DisplayLease {
    acquire_display(*id, operations, context, thread::sleep)
        .map_or(std::ptr::null_mut(), |lease| Box::into_raw(Box::new(lease)))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vdisplay_remove(lease: *mut DisplayLease) {
    if !lease.is_null() {
        drop(unsafe { Box::from_raw(lease) });
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct DisplayRect {
    x: i32,
    y: i32,
    width: u32,
    height: u32,
}

impl DisplayRect {
    fn edges(self) -> [i64; 4] {
        let [left, top] = [self.x.into(), self.y.into()];
        [
            left,
            top,
            left + i64::from(self.width),
            top + i64::from(self.height),
        ]
    }
}

fn connected_layout(mut remaining: Vec<DisplayRect>, first: DisplayRect) -> bool {
    let mut connected = vec![first];
    let mut index = 0;
    while let Some(display) = connected.get(index).copied() {
        let [left, top, right, bottom] = display.edges();
        let mut next = 0;
        while let Some(other) = remaining.get(next).copied() {
            let [x, y, r, b] = other.edges();
            let overlap_x = left.max(x) < right.min(r);
            let overlap_y = top.max(y) < bottom.min(b);
            if (overlap_y && (right == x || r == left)) || (overlap_x && (bottom == y || b == top))
            {
                connected.push(remaining.swap_remove(next));
            } else {
                next += 1;
            }
        }
        index += 1;
    }
    remaining.is_empty()
}

fn plan_layout(
    original: DisplayRect,
    mut requested: DisplayRect,
    other: &[DisplayRect],
    isolated: bool,
) -> Option<DisplayRect> {
    if requested.width == 0 || requested.height == 0 {
        return None;
    }
    if isolated
        && (original.x != 0 || original.y != 0)
        && let Some(anchor) = other
            .iter()
            .map(|screen| screen.edges())
            .max_by_key(|e| (e[2], e[3]))
    {
        requested.x = i32::try_from(anchor[2]).ok()?;
        // Share one row with the nearest edge while keeping the virtual screen at the bottom right.
        requested.y = i32::try_from(anchor[3] - 1).ok()?;
    }
    if original == requested || other.is_empty() {
        return Some(requested);
    }
    let [left, top, right, bottom] = requested.edges();
    if other.iter().any(|screen| {
        let [x, y, r, b] = screen.edges();
        screen.width == 0
            || screen.height == 0
            || (left.max(x) < right.min(r) && top.max(y) < bottom.min(b))
    }) || !connected_layout(other.to_vec(), requested)
    {
        return None;
    }
    Some(requested)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vdisplay_layout(
    original: &DisplayRect,
    requested: &mut DisplayRect,
    other: *const DisplayRect,
    count: usize,
    isolated: bool,
) -> bool {
    let other = if count == 0 {
        &[]
    } else {
        unsafe { std::slice::from_raw_parts(other, count) }
    };
    if let Some(layout) = plan_layout(*original, *requested, other, isolated) {
        *requested = layout;
        true
    } else {
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn isolated_layout_moves_only_the_virtual_screen_and_keeps_the_primary_origin() {
        let screen = |x, y, width, height| DisplayRect {
            x,
            y,
            width,
            height,
        };
        let primary = screen(0, 0, 1920, 1080);
        let left = screen(-1600, 200, 1600, 900);
        let right = screen(1920, -180, 2560, 1440);
        let virtual_screen = screen(160, 1080, 1280, 720);
        let physical = [left, right, primary];
        assert_eq!(
            plan_layout(virtual_screen, virtual_screen, &physical, true),
            Some(screen(4480, 1259, 1280, 720))
        );
        assert_eq!(plan_layout(primary, primary, &[], true), Some(primary));
        assert_eq!(
            plan_layout(primary, primary, &[left, right], true),
            Some(primary)
        );
    }

    #[test]
    fn rejects_a_resize_that_overlaps_or_a_move_that_breaks_the_topology() {
        let left = DisplayRect {
            x: 0,
            y: 0,
            width: 100,
            height: 100,
        };
        let bridge = DisplayRect { x: 100, ..left };
        let right = DisplayRect { x: 200, ..left };
        let wider = DisplayRect {
            width: 101,
            ..bridge
        };
        assert!(plan_layout(bridge, wider, &[left, right], false).is_none());
        assert!(plan_layout(bridge, bridge, &[left, right], true).is_none());
    }

    #[derive(Default)]
    struct Mock {
        opens: usize,
        pings: usize,
        closed: Vec<usize>,
    }

    static MOCK: Mutex<Mock> = Mutex::new(Mock {
        opens: 0,
        pings: 0,
        closed: Vec::new(),
    });

    extern "C" fn open(out: &mut Opened) -> i32 {
        let mut mock = MOCK.lock().unwrap();
        mock.opens += 1;
        if mock.opens == 1 {
            return FAILED;
        }
        out.handle = mock.opens;
        out.watchdog_ms = if mock.opens == 2 { 2 } else { 60_000 };
        READY
    }

    extern "C" fn ping(handle: usize) -> bool {
        let mut mock = MOCK.lock().unwrap();
        mock.pings += 1;
        handle != 2 || mock.pings == 3
    }

    extern "C" fn close(handle: usize) {
        MOCK.lock().unwrap().closed.push(handle);
    }

    #[test]
    fn driver_limits_open_attempts_and_recovers_after_consecutive_failures() {
        const OPERATIONS: Operations = Operations { open, ping, close };
        static TEST_DRIVER: Driver = Driver::new();
        assert_eq!(TEST_DRIVER.ensure(OPERATIONS), FAILED);
        assert_eq!(TEST_DRIVER.ensure(OPERATIONS), FAILED);
        assert_eq!(MOCK.lock().unwrap().opens, 1);
        TEST_DRIVER.state.lock().unwrap().retry_at = None;
        assert_eq!(TEST_DRIVER.ensure(OPERATIONS), READY);

        let deadline = Instant::now() + Duration::from_secs(2);
        while TEST_DRIVER.status() == READY && Instant::now() < deadline {
            thread::sleep(Duration::from_millis(2));
        }
        assert_eq!(TEST_DRIVER.status(), WATCHDOG_FAILED);
        assert!(!TEST_DRIVER.with_handle(|_| true));
        {
            let mock = MOCK.lock().unwrap();
            assert_eq!(mock.pings, 7);
            assert_eq!(mock.closed, [2]);
        }

        assert_eq!(TEST_DRIVER.ensure(OPERATIONS), READY);
        assert!(TEST_DRIVER.with_handle(|handle| handle == 3));
        TEST_DRIVER.shutdown();
        assert_eq!(TEST_DRIVER.ensure(OPERATIONS), UNKNOWN);
        assert_eq!(MOCK.lock().unwrap().closed, [2, 3]);
    }

    #[test]
    fn acquisition_checks_after_the_last_delay_and_rolls_back_a_missing_target() {
        use std::{
            ptr::NonNull,
            sync::atomic::{AtomicU32, Ordering},
        };

        static REMOVED: AtomicU32 = AtomicU32::new(0);
        struct Monitor {
            added: bool,
            queries: usize,
            visible_on: usize,
        }
        extern "C" fn add(context: *mut c_void) -> bool {
            unsafe { (*context.cast::<Monitor>()).added }
        }
        extern "C" fn resolve(context: *mut c_void) -> bool {
            let monitor = unsafe { &mut *context.cast::<Monitor>() };
            monitor.queries += 1;
            monitor.queries >= monitor.visible_on
        }
        extern "C" fn remove(id: &DisplayId) {
            REMOVED.fetch_add(id.data1, Ordering::SeqCst);
        }
        const OPERATIONS: DisplayOperations = DisplayOperations {
            add,
            resolve,
            remove,
        };
        let id = DisplayId {
            data1: 9,
            data2: 0,
            data3: 0,
            data4: [0; 8],
        };
        let mut monitor = Monitor {
            added: true,
            queries: 0,
            visible_on: 7,
        };
        let mut total_wait = Duration::ZERO;
        let lease = acquire_display(
            id,
            &OPERATIONS,
            NonNull::from(&mut monitor).as_ptr().cast(),
            |delay| total_wait += delay,
        );
        assert_eq!(total_wait, Duration::from_millis(1260));
        assert_eq!(monitor.queries, 7);
        assert_eq!(REMOVED.load(Ordering::SeqCst), 0);
        drop(lease.expect("monitor appeared after final delay"));
        assert_eq!(REMOVED.load(Ordering::SeqCst), 9);

        monitor.queries = 0;
        monitor.visible_on = 8;
        assert!(
            acquire_display(
                id,
                &OPERATIONS,
                NonNull::from(&mut monitor).as_ptr().cast(),
                |_| {}
            )
            .is_none()
        );
        assert_eq!(monitor.queries, 7);
        assert_eq!(REMOVED.load(Ordering::SeqCst), 18);

        monitor.added = false;
        monitor.queries = 0;
        assert!(
            acquire_display(
                id,
                &OPERATIONS,
                NonNull::from(&mut monitor).as_ptr().cast(),
                |_| {}
            )
            .is_none()
        );
        assert_eq!(monitor.queries, 0);
        assert_eq!(REMOVED.load(Ordering::SeqCst), 18);
    }
}
