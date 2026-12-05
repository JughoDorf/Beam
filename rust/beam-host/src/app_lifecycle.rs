use std::{
    ffi::c_void,
    thread,
    time::{Duration, Instant},
};

const PREPARE: u8 = 0;
const MARK_RUNNING: u8 = 1;
const DETACHED: u8 = 2;
const MAIN: u8 = 3;
const UNDO: u8 = 4;
const COMMIT_PREPARATION: u8 = 5;

const DONE: u8 = 0;
const PERMISSION_DENIED: u8 = 1;

const IDLE: u8 = 0;
const ACTIVE: u8 = 1;
const AUTO_DETACH: u8 = 2;
const EXITED: u8 = 3;
const AUTO_DETACH_MS: i64 = 5_000;

type Invoke = unsafe extern "C" fn(*mut c_void, u8, usize) -> u8;

fn launch(
    prep_count: usize,
    detached_count: usize,
    has_main: bool,
    mut invoke: impl FnMut(u8, usize) -> u8,
) -> bool {
    for index in 0..prep_count {
        match invoke(PREPARE, index) {
            DONE => {}
            PERMISSION_DENIED if !has_main => {}
            _ => return false,
        }
        if invoke(COMMIT_PREPARATION, index + 1) != DONE {
            return false;
        }
    }

    if invoke(MARK_RUNNING, 0) != DONE {
        return false;
    }
    for index in 0..detached_count {
        invoke(DETACHED, index);
    }
    !has_main || invoke(MAIN, 0) == DONE
}

fn rollback(prepared: usize, mut invoke: impl FnMut(u8, usize) -> u8) {
    for index in (0..prepared).rev() {
        invoke(UNDO, index);
    }
}

/// The native adapter must stay valid for this call and must not unwind.
#[unsafe(no_mangle)]
extern "C" fn beam_app_launch(
    context: *mut c_void,
    invoke: Invoke,
    prep_count: usize,
    detached_count: usize,
    has_main: bool,
) -> bool {
    launch(prep_count, detached_count, has_main, |step, index| unsafe {
        invoke(context, step, index)
    })
}

#[unsafe(no_mangle)]
extern "C" fn beam_app_rollback(context: *mut c_void, invoke: Invoke, prepared: usize) {
    rollback(prepared, |step, index| unsafe {
        invoke(context, step, index)
    });
}

#[repr(C)]
struct Watch {
    group_running: unsafe extern "C" fn(*mut c_void) -> bool,
    child_running: unsafe extern "C" fn(*mut c_void) -> bool,
}

fn observe(
    is_detached: bool,
    wait_all: bool,
    has_child: bool,
    auto_detach: bool,
    elapsed_ms: i64,
    group_running: impl FnOnce() -> bool,
    child_running: impl FnOnce() -> bool,
) -> u8 {
    if is_detached || (wait_all && group_running()) || (has_child && child_running()) {
        ACTIVE
    } else if !has_child {
        IDLE
    } else if auto_detach && (0..AUTO_DETACH_MS).contains(&elapsed_ms) {
        AUTO_DETACH
    } else {
        EXITED
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_app_observe(
    context: *mut c_void,
    watch: &Watch,
    is_detached: bool,
    wait_all: bool,
    has_child: bool,
    auto_detach: bool,
    elapsed_ms: i64,
) -> u8 {
    observe(
        is_detached,
        wait_all,
        has_child,
        auto_detach,
        elapsed_ms,
        || unsafe { (watch.group_running)(context) },
        || unsafe { (watch.child_running)(context) },
    )
}

#[repr(u8)]
enum ExitNotice {
    Immediate,
    Declined,
    Waiting,
    Completed,
    TimedOut,
}

fn wait_for_group(
    timeout: Duration,
    mut running: impl FnMut() -> bool,
    now: impl Fn() -> Instant,
    mut wait: impl FnMut(Duration),
) -> bool {
    let start = now();
    while running() {
        let remaining = timeout.saturating_sub(now().duration_since(start));
        if remaining.is_zero() {
            return false;
        }
        wait(remaining.min(Duration::from_millis(100)));
    }
    true
}

#[repr(C)]
struct Group {
    running: unsafe extern "C" fn(*mut c_void) -> bool,
    request_exit: unsafe extern "C" fn(*mut c_void) -> bool,
    force_close: unsafe extern "C" fn(*mut c_void),
    detach_child: unsafe extern "C" fn(*mut c_void),
    notice: unsafe extern "C" fn(*mut c_void, u8),
}

/// The adapter owns the child and job handles for the whole call.
#[unsafe(no_mangle)]
extern "C" fn beam_app_close_group(context: *mut c_void, group: &Group, timeout_seconds: i64) {
    let running = || unsafe { (group.running)(context) };
    let notice = |event: ExitNotice| unsafe { (group.notice)(context, event as u8) };
    if running() {
        let timeout = Duration::from_secs(timeout_seconds.max(0) as u64);
        if timeout.is_zero() {
            notice(ExitNotice::Immediate);
        } else if unsafe { (group.request_exit)(context) } {
            notice(ExitNotice::Waiting);
            if wait_for_group(timeout, running, Instant::now, thread::sleep) {
                notice(ExitNotice::Completed);
            } else {
                notice(ExitNotice::TimedOut);
            }
        } else {
            notice(ExitNotice::Declined);
        }
        // The adapter closes the job object even after a graceful exit.
        unsafe { (group.force_close)(context) };
    }
    unsafe { (group.detach_child)(context) };
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_failed_prepare_rolls_back_only_prior_steps_in_reverse_order() {
        let mut prepared = 0;
        let mut steps = Vec::new();
        assert!(!launch(4, 1, true, |step, index| {
            steps.push((step, index));
            if step == COMMIT_PREPARATION {
                prepared = index;
            }
            if step == PREPARE && index == 2 {
                2
            } else {
                DONE
            }
        }));
        rollback(prepared, |step, index| {
            steps.push((step, index));
            2 // A failed undo must not prevent the earlier undo.
        });
        assert_eq!(
            steps,
            [
                (PREPARE, 0),
                (COMMIT_PREPARATION, 1),
                (PREPARE, 1),
                (COMMIT_PREPARATION, 2),
                (PREPARE, 2),
                (UNDO, 1),
                (UNDO, 0),
            ]
        );
    }

    #[test]
    fn desktop_tolerates_unavailable_permissions_and_detached_spawn_errors() {
        let mut steps = Vec::new();
        assert!(launch(1, 2, false, |step, index| {
            steps.push((step, index));
            match step {
                PREPARE => PERMISSION_DENIED,
                DETACHED => 2,
                _ => DONE,
            }
        }));
        assert_eq!(
            steps,
            [
                (PREPARE, 0),
                (COMMIT_PREPARATION, 1),
                (MARK_RUNNING, 0),
                (DETACHED, 0),
                (DETACHED, 1),
            ]
        );
        assert!(!launch(1, 1, true, |step, _| {
            assert_eq!(step, PREPARE);
            PERMISSION_DENIED
        }));
    }

    #[test]
    fn watches_the_group_before_the_child_and_limits_auto_detach_to_five_seconds() {
        let skip = || panic!("probe should be skipped");
        let exited = || false;
        assert_eq!(observe(true, true, true, false, 0, skip, skip), ACTIVE);
        assert_eq!(
            observe(false, true, true, true, 7000, || true, skip),
            ACTIVE
        );
        assert_eq!(
            observe(false, false, true, false, 7000, skip, || true),
            ACTIVE
        );
        assert_eq!(
            observe(false, false, true, true, 4999, skip, exited),
            AUTO_DETACH
        );
        assert_eq!(
            observe(false, false, true, true, 5000, skip, exited),
            EXITED
        );
        assert_eq!(observe(false, false, false, true, 4999, skip, skip), IDLE);
    }

    #[test]
    fn graceful_exit_releases_early_and_wait_never_exceeds_its_budget() {
        use std::cell::Cell;
        let elapsed = Cell::new(Duration::ZERO);
        let start = Instant::now();
        let now = || start + elapsed.get();
        let sleep = |part| elapsed.set(elapsed.get() + part);
        assert!(wait_for_group(
            Duration::from_secs(3),
            || elapsed.get() < Duration::from_millis(225),
            now,
            sleep,
        ));
        assert_eq!(elapsed.get(), Duration::from_millis(300));
        elapsed.set(Duration::ZERO);
        assert!(!wait_for_group(
            Duration::from_millis(257),
            || true,
            now,
            sleep,
        ));
        assert_eq!(elapsed.get(), Duration::from_millis(257));
    }
}
