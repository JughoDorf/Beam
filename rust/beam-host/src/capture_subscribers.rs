use std::{
    collections::VecDeque,
    ffi::c_void,
    ptr::NonNull,
    sync::{Condvar, Mutex},
};

const PENDING_LIMIT: usize = 30;

#[repr(C)]
struct Operations {
    running: unsafe extern "C" fn(*mut c_void) -> bool,
    release: unsafe extern "C" fn(*mut c_void),
    publish: unsafe extern "C" fn(*mut c_void, *const c_void),
    discard: unsafe extern "C" fn(*mut c_void),
    copy_config: unsafe extern "C" fn(*mut c_void, *mut c_void) -> bool,
}

struct Subscriber {
    context: NonNull<c_void>,
    operations: &'static Operations,
    fps: i32,
}

// The native context owns a configuration snapshot and a synchronized image
// event. Operations may be called by the capture and stopping threads.
unsafe impl Send for Subscriber {}

impl Subscriber {
    fn running(&self) -> bool {
        unsafe { (self.operations.running)(self.context.as_ptr()) }
    }

    fn copy_config(&self, destination: *mut c_void) -> bool {
        unsafe { (self.operations.copy_config)(self.context.as_ptr(), destination) }
    }
}

impl Drop for Subscriber {
    fn drop(&mut self) {
        unsafe { (self.operations.release)(self.context.as_ptr()) };
    }
}

#[derive(Default)]
struct Queue {
    pending: VecDeque<Subscriber>,
    active: Vec<Subscriber>,
    closed: bool,
}

impl Queue {
    fn start_pending(&mut self) {
        self.active
            .extend(self.pending.drain(..).filter(Subscriber::running));
    }
}

struct CaptureSubscribers {
    operations: &'static Operations,
    state: Mutex<Queue>,
    available: Condvar,
}

impl CaptureSubscribers {
    fn new(operations: &'static Operations) -> Self {
        Self {
            operations,
            state: Mutex::default(),
            available: Condvar::new(),
        }
    }

    fn enqueue(&self, context: NonNull<c_void>, fps: i32) -> bool {
        let subscriber = Subscriber {
            context,
            operations: self.operations,
            fps,
        };
        let mut state = self.state.lock().expect("capture subscribers");
        if state.closed || state.pending.len() == PENDING_LIMIT {
            return false;
        }
        state.pending.push_back(subscriber);
        drop(state);
        self.available.notify_one();
        true
    }

    fn initial(&self, destination: *mut c_void) -> bool {
        let mut state = self.state.lock().expect("capture subscribers");
        while !state.closed {
            while let Some(subscriber) = state.pending.pop_front() {
                if subscriber.running() {
                    if !subscriber.copy_config(destination) {
                        return false;
                    }
                    state.active.push(subscriber);
                    return true;
                }
            }
            state = self.available.wait(state).expect("capture subscribers");
        }
        false
    }

    fn frame(&self, image: *const c_void) -> i32 {
        let mut state = self.state.lock().expect("capture subscribers");
        state.active.retain(|subscriber| {
            if !subscriber.running() {
                return false;
            }
            if !image.is_null() {
                unsafe { (self.operations.publish)(subscriber.context.as_ptr(), image) };
            }
            true
        });
        // New subscriptions receive the next frame, never a frame that was
        // already in flight when the subscriber joined.
        state.start_pending();
        state
            .active
            .iter()
            .map(|subscriber| subscriber.fps)
            .max()
            .unwrap_or(0)
    }

    fn discard(&self) {
        let mut state = self.state.lock().expect("capture subscribers");
        state.active.retain(|subscriber| {
            if !subscriber.running() {
                return false;
            }
            unsafe { (self.operations.discard)(subscriber.context.as_ptr()) };
            true
        });
    }

    fn update_config(&self, destination: *mut c_void) -> bool {
        let mut state = self.state.lock().expect("capture subscribers");
        state.active.retain(Subscriber::running);
        state.start_pending();
        state
            .active
            .first()
            .is_none_or(|first| first.copy_config(destination))
    }

    fn stop(&self) {
        let (pending, active) = {
            let mut state = self.state.lock().expect("capture subscribers");
            state.closed = true;
            (
                std::mem::take(&mut state.pending),
                std::mem::take(&mut state.active),
            )
        };
        self.available.notify_all();
        drop((pending, active));
    }
}

/// The operations must outlive the queue. Callbacks must not unwind or reenter
/// the queue. A published image is only borrowed for the call.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_create(
    operations: &'static Operations,
) -> *mut CaptureSubscribers {
    Box::into_raw(Box::new(CaptureSubscribers::new(operations)))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_capture_subscribers_free(feed: *mut CaptureSubscribers) {
    drop(unsafe { Box::from_raw(feed) });
}

// Ownership of the native subscriber is transferred even if admission fails.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_enqueue(
    feed: &CaptureSubscribers,
    context: NonNull<c_void>,
    fps: i32,
) -> bool {
    feed.enqueue(context, fps)
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_initial(
    feed: &CaptureSubscribers,
    destination: *mut c_void,
) -> bool {
    feed.initial(destination)
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_frame(
    feed: &CaptureSubscribers,
    image: *const c_void,
) -> i32 {
    feed.frame(image)
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_discard(feed: &CaptureSubscribers) {
    feed.discard();
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_update_config(
    feed: &CaptureSubscribers,
    destination: *mut c_void,
) -> bool {
    feed.update_config(destination)
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_subscribers_stop(feed: &CaptureSubscribers) {
    feed.stop();
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        ptr,
        sync::{
            Arc,
            atomic::{AtomicBool, AtomicUsize, Ordering::Relaxed},
        },
    };

    struct Sink {
        fps: i32,
        running: AtomicBool,
        released: AtomicUsize,
        discarded: AtomicUsize,
        frames: Mutex<Vec<u32>>,
    }

    impl Sink {
        fn new(fps: i32) -> Arc<Self> {
            Arc::new(Self {
                fps,
                running: AtomicBool::new(true),
                released: AtomicUsize::new(0),
                discarded: AtomicUsize::new(0),
                frames: Mutex::default(),
            })
        }

        fn join(self: &Arc<Self>, feed: &CaptureSubscribers) -> bool {
            let context = NonNull::new(Box::into_raw(Box::new(Arc::clone(self))).cast()).unwrap();
            feed.enqueue(context, self.fps)
        }

        unsafe fn get<'a>(context: *mut c_void) -> &'a Self {
            unsafe { &*context.cast::<Arc<Self>>() }
        }
    }

    static OPERATIONS: Operations = {
        unsafe extern "C" fn running(context: *mut c_void) -> bool {
            unsafe { Sink::get(context) }.running.load(Relaxed)
        }
        unsafe extern "C" fn release(context: *mut c_void) {
            let sink = unsafe { Box::from_raw(context.cast::<Arc<Sink>>()) };
            sink.released.fetch_add(1, Relaxed);
        }
        unsafe extern "C" fn publish(context: *mut c_void, frame: *const c_void) {
            let sink = unsafe { Sink::get(context) };
            sink.frames
                .lock()
                .unwrap()
                .push(unsafe { *frame.cast::<u32>() });
        }
        unsafe extern "C" fn discard(context: *mut c_void) {
            unsafe { Sink::get(context) }
                .discarded
                .fetch_add(1, Relaxed);
        }
        unsafe extern "C" fn copy_config(context: *mut c_void, destination: *mut c_void) -> bool {
            let sink = unsafe { Sink::get(context) };
            unsafe { *destination.cast::<i32>() = sink.fps };
            true
        }
        Operations {
            running,
            release,
            publish,
            discard,
            copy_config,
        }
    };

    #[test]
    fn publishes_to_active_viewers_and_recomputes_fps_when_the_fastest_leaves() {
        let feed = CaptureSubscribers::new(&OPERATIONS);
        let slow = Sink::new(30);
        let fast = Sink::new(60);
        assert!(slow.join(&feed));
        assert!(fast.join(&feed));

        let mut fps = 0;
        let config = ptr::from_mut(&mut fps).cast();
        assert!(feed.initial(config));
        assert_eq!(fps, 30);
        assert_eq!(feed.frame(ptr::from_ref(&1_u32).cast()), 60);
        assert_eq!(feed.frame(ptr::from_ref(&2_u32).cast()), 60);
        fast.running.store(false, Relaxed);
        assert_eq!(feed.frame(ptr::from_ref(&3_u32).cast()), 30);
        feed.discard();
        assert_eq!(*slow.frames.lock().unwrap(), [1, 2, 3]);
        assert_eq!(*fast.frames.lock().unwrap(), [2]);
        assert_eq!(fast.released.load(Relaxed), 1);
        assert_eq!(slow.discarded.load(Relaxed), 1);

        slow.running.store(false, Relaxed);
        let latest = Sink::new(45);
        assert!(latest.join(&feed));
        assert!(feed.update_config(config));
        assert_eq!(fps, 45);
        assert_eq!(slow.released.load(Relaxed), 1);
        feed.stop();
        assert_eq!(latest.released.load(Relaxed), 1);
    }

    #[test]
    fn overflow_and_shutdown_preserve_and_release_all_admitted_subscriptions() {
        let feed = CaptureSubscribers::new(&OPERATIONS);
        let accepted = Sink::new(60);
        let extra = Sink::new(120);
        for _ in 0..PENDING_LIMIT {
            assert!(accepted.join(&feed));
        }
        assert!(!extra.join(&feed));
        assert_eq!(extra.released.load(Relaxed), 1);
        assert_eq!(accepted.released.load(Relaxed), 0);

        let mut fps = 0;
        assert!(feed.initial(ptr::from_mut(&mut fps).cast()));
        assert_eq!(fps, 60);
        feed.stop();
        assert_eq!(accepted.released.load(Relaxed), PENDING_LIMIT);
        assert!(!extra.join(&feed));
        assert!(!feed.initial(ptr::from_mut(&mut fps).cast()));
        assert_eq!(extra.released.load(Relaxed), 2);
    }
}
