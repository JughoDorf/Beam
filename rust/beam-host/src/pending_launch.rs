use std::{
    ffi::c_void,
    ptr::NonNull,
    sync::Mutex,
    time::{Duration, Instant},
};

struct Launch {
    id: u32,
    deadline: Instant,
    owner: NonNull<c_void>,
    release: unsafe extern "C" fn(*mut c_void),
    announced: bool,
}

// The bridge stores a C++ shared pointer holder. Its immutable reference and
// destructor can be used on either of the server workers.
unsafe impl Send for Launch {}

impl Drop for Launch {
    fn drop(&mut self) {
        unsafe { (self.release)(self.owner.as_ptr()) };
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Transition {
    Preparing,
    Announcing(u32),
}

#[derive(Debug, PartialEq, Eq)]
#[repr(u8)]
enum Announce {
    Unavailable,
    Start,
    AlreadyStarted,
}

#[derive(Default)]
struct State {
    launch: Option<Launch>,
    transition: Option<Transition>,
}

#[derive(Default)]
pub struct PendingLaunch(Mutex<State>);

impl PendingLaunch {
    fn with_live<T>(&self, now: Instant, use_live: impl FnOnce(&mut State) -> T) -> T {
        let mut state = self.0.lock().unwrap();
        let expired = if state
            .launch
            .as_ref()
            .is_some_and(|launch| launch.deadline <= now)
        {
            state.launch.take()
        } else {
            None
        };
        let result = use_live(&mut state);
        drop(state);
        drop(expired);
        result
    }

    fn reserve(&self, now: Instant) -> bool {
        self.with_live(now, |state| {
            if state.transition.is_some() || state.launch.is_some() {
                return false;
            }
            state.transition = Some(Transition::Preparing);
            true
        })
    }

    fn publish(&self, launch: Launch) -> bool {
        let mut state = self.0.lock().unwrap();
        if state.transition != Some(Transition::Preparing) || state.launch.is_some() {
            return false;
        }
        state.launch = Some(launch);
        true
    }

    fn release(&self) {
        let mut state = self.0.lock().unwrap();
        if state.transition == Some(Transition::Preparing) {
            state.transition = None;
        }
    }

    fn begin_announce(&self, id: u32, now: Instant) -> Announce {
        self.with_live(now, |state| {
            let Some(launch) = state.launch.as_ref().filter(|launch| launch.id == id) else {
                return Announce::Unavailable;
            };
            if launch.announced {
                return Announce::AlreadyStarted;
            }
            if state.transition.is_some() {
                return Announce::Unavailable;
            }
            state.transition = Some(Transition::Announcing(id));
            Announce::Start
        })
    }

    fn finish_announce(&self, id: u32, started: bool) {
        let mut state = self.0.lock().unwrap();
        if state.transition == Some(Transition::Announcing(id)) {
            if started && let Some(launch) = &mut state.launch {
                launch.announced = true;
            }
            state.transition = None;
        }
    }

    fn clear(&self, id: u32) {
        let mut state = self.0.lock().unwrap();
        if state.launch.as_ref().is_some_and(|launch| launch.id == id) {
            let previous = state.launch.take();
            drop(state);
            drop(previous);
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_new() -> *mut PendingLaunch {
    Box::into_raw(Box::new(PendingLaunch::default()))
}

/// The RTSP server and its launch producers have stopped using this handle.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_launch_free(pending: *mut PendingLaunch) {
    drop(unsafe { Box::from_raw(pending) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_reserve(pending: &PendingLaunch) -> bool {
    pending.reserve(Instant::now())
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_release(pending: &PendingLaunch) {
    pending.release();
}

/// Consumes the native holder and publishes it only for the reserved producer.
#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_raise(
    pending: &PendingLaunch,
    id: u32,
    timeout_ms: u32,
    owner: NonNull<c_void>,
    release: unsafe extern "C" fn(*mut c_void),
) -> bool {
    pending.publish(Launch {
        id,
        deadline: Instant::now() + Duration::from_millis(timeout_ms.into()),
        owner,
        release,
        announced: false,
    })
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_begin_announce(pending: &PendingLaunch, id: u32) -> Announce {
    pending.begin_announce(id, Instant::now())
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_finish_announce(pending: &PendingLaunch, id: u32, started: bool) {
    pending.finish_announce(id, started);
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_clear(pending: &PendingLaunch, id: u32) {
    pending.clear(id);
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_view(
    pending: &PendingLaunch,
    output: NonNull<c_void>,
    clone: unsafe extern "C" fn(*const c_void, *mut c_void),
) {
    pending.with_live(Instant::now(), |state| {
        if let Some(launch) = &state.launch {
            unsafe { clone(launch.owner.as_ptr(), output.as_ptr()) };
        }
    });
}

/// Returns an upper bound on the remaining validity in milliseconds, or
/// UINT32_MAX when no launch is pending. This also retires expired launches.
#[unsafe(no_mangle)]
extern "C" fn beam_pending_launch_wait_ms(pending: &PendingLaunch) -> u32 {
    let now = Instant::now();
    pending.with_live(now, |state| {
        state.launch.as_ref().map_or(u32::MAX, |launch| {
            let millis = (launch.deadline - now).as_nanos().div_ceil(1_000_000);
            millis.min(u128::from(u32::MAX - 1)) as u32
        })
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{
        Arc,
        atomic::{AtomicUsize, Ordering},
    };

    unsafe extern "C" fn release(owner: *mut c_void) {
        let releases = unsafe { Box::from_raw(owner.cast::<Arc<AtomicUsize>>()) };
        releases.fetch_add(1, Ordering::Relaxed);
    }

    fn launch(id: u32, deadline: Instant, frees: &Arc<AtomicUsize>) -> Launch {
        Launch {
            id,
            deadline,
            owner: NonNull::from(Box::leak(Box::new(Arc::clone(frees)))).cast(),
            release,
            announced: false,
        }
    }

    #[test]
    fn reserves_one_producer_and_releases_expired_launches_and_failed_requests() {
        let pending = PendingLaunch::default();
        let frees = Arc::new(AtomicUsize::new(0));
        let now = Instant::now();
        let deadline = now + Duration::from_secs(3);
        assert!(!pending.publish(launch(1, deadline, &frees)));
        assert!(pending.reserve(now));
        assert!(!pending.reserve(now));
        pending.release();

        assert!(pending.reserve(now));
        assert!(pending.publish(launch(2, deadline, &frees)));
        pending.release();
        assert!(!pending.reserve(now));
        pending.clear(1);
        assert!(!pending.reserve(now));
        assert!(pending.reserve(deadline));
        assert_eq!(pending.begin_announce(2, deadline), Announce::Unavailable);
        pending.release();
        assert_eq!(frees.load(Ordering::Relaxed), 2);
    }

    #[test]
    fn announces_once_without_consuming_play_and_serializes_start_even_after_clear() {
        let pending = PendingLaunch::default();
        let frees = Arc::new(AtomicUsize::new(0));
        let now = Instant::now();
        let deadline = now + Duration::from_secs(3);
        assert!(pending.reserve(now));
        assert!(pending.publish(launch(1, deadline, &frees)));
        pending.release();
        assert_eq!(pending.begin_announce(2, now), Announce::Unavailable);
        assert_eq!(pending.begin_announce(1, now), Announce::Start);
        assert_eq!(pending.begin_announce(1, now), Announce::Unavailable);
        pending.finish_announce(1, false);
        assert_eq!(pending.begin_announce(1, now), Announce::Start);
        pending.finish_announce(1, true);
        assert_eq!(pending.begin_announce(1, now), Announce::AlreadyStarted);
        assert_eq!(
            pending.with_live(now, |state| state.launch.as_ref().map(|launch| launch.id)),
            Some(1)
        );
        pending.clear(1);

        assert!(pending.reserve(now));
        assert!(pending.publish(launch(2, deadline, &frees)));
        pending.release();
        assert_eq!(pending.begin_announce(2, now), Announce::Start);
        pending.clear(2);
        assert!(!pending.reserve(deadline));
        pending.finish_announce(2, true);
        assert!(pending.reserve(deadline));
        pending.release();
        assert_eq!(frees.load(Ordering::Relaxed), 2);
    }
}
