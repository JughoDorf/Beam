use std::{
    ffi::c_void,
    ptr::NonNull,
    sync::{
        Condvar, Mutex,
        atomic::{AtomicU8, Ordering},
    },
    time::Duration,
};

const STOPPED: u8 = 0;
const EMPTY: u8 = 1;
const READY: u8 = 2;

#[derive(Clone, Copy)]
#[repr(C)]
struct Operations {
    copy: unsafe extern "C" fn(*mut c_void, *const c_void),
    take: unsafe extern "C" fn(*mut c_void, *mut c_void),
    clear: unsafe extern "C" fn(*mut c_void),
}

struct NativeSlot {
    location: NonNull<c_void>,
    operations: Operations,
}

// The platform keeps this slot at a fixed address until the mailbox is freed.
// Access to the slot is serialized by the Rust mutex.
unsafe impl Send for NativeSlot {}

struct Mailbox {
    slot: Mutex<NativeSlot>,
    status: AtomicU8,
    available: Condvar,
}

impl Mailbox {
    fn new(location: NonNull<c_void>, operations: Operations) -> Self {
        Self {
            slot: Mutex::new(NativeSlot {
                location,
                operations,
            }),
            status: AtomicU8::new(EMPTY),
            available: Condvar::new(),
        }
    }

    fn status(&self) -> u8 {
        // Consumers of this hint must still lock before accessing the slot.
        self.status.load(Ordering::Relaxed)
    }

    fn publish(&self, reference: *const c_void) {
        let slot = self.slot.lock().expect("capture frame");
        let previous = self.status();
        if previous == STOPPED {
            return;
        }
        unsafe { (slot.operations.copy)(slot.location.as_ptr(), reference) };
        self.status.store(READY, Ordering::Relaxed);
        drop(slot);
        if previous == EMPTY {
            self.available.notify_one();
        }
    }

    fn receive(&self, destination: *mut c_void, timeout: Duration) -> bool {
        let mut slot = self.slot.lock().expect("capture frame");
        if self.status() == EMPTY && !timeout.is_zero() {
            (slot, _) = self
                .available
                .wait_timeout_while(slot, timeout, |_| self.status() == EMPTY)
                .expect("capture frame");
        }
        if self.status() != READY {
            return false;
        }
        unsafe { (slot.operations.take)(slot.location.as_ptr(), destination) };
        self.status.store(EMPTY, Ordering::Relaxed);
        true
    }

    fn discard(&self) {
        let slot = self.slot.lock().expect("capture frame");
        if self.status() == READY {
            unsafe { (slot.operations.clear)(slot.location.as_ptr()) };
            self.status.store(EMPTY, Ordering::Relaxed);
        }
    }

    fn stop(&self) {
        let slot = self.slot.lock().expect("capture frame");
        if self.status() == READY {
            unsafe { (slot.operations.clear)(slot.location.as_ptr()) };
        }
        self.status.store(STOPPED, Ordering::Relaxed);
        drop(slot);
        self.available.notify_all();
    }
}

/// This slot remains valid through free. Callbacks run inside the slot's
/// mutex and must not unwind or reenter the mailbox.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_create(
    slot: NonNull<c_void>,
    operations: &Operations,
) -> *mut Mailbox {
    Box::into_raw(Box::new(Mailbox::new(slot, *operations)))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_capture_frames_free(mailbox: *mut Mailbox) {
    let mailbox = unsafe { Box::from_raw(mailbox) };
    mailbox.stop();
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_publish(mailbox: &Mailbox, frame: *const c_void) {
    mailbox.publish(frame);
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_receive(
    mailbox: &Mailbox,
    frame: *mut c_void,
    wait_ns: i64,
) -> bool {
    mailbox.receive(frame, Duration::from_nanos(wait_ns.max(0) as u64))
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_ready(mailbox: &Mailbox) -> bool {
    mailbox.status() == READY
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_running(mailbox: &Mailbox) -> bool {
    mailbox.status() != STOPPED
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_discard(mailbox: &Mailbox) {
    mailbox.discard();
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_frames_stop(mailbox: &Mailbox) {
    mailbox.stop();
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{ptr, sync::Arc, thread};

    type Frame = Option<Arc<u64>>;

    unsafe extern "C" fn copy(slot: *mut c_void, reference: *const c_void) {
        unsafe { (*slot.cast::<Frame>()).clone_from(&*reference.cast::<Frame>()) };
    }

    unsafe extern "C" fn take(slot: *mut c_void, destination: *mut c_void) {
        unsafe { *destination.cast::<Frame>() = (*slot.cast::<Frame>()).take() };
    }

    unsafe extern "C" fn clear(slot: *mut c_void) {
        unsafe { *slot.cast::<Frame>() = None };
    }

    const OPERATIONS: Operations = Operations { copy, take, clear };

    #[test]
    fn replacing_discarding_and_stopping_release_the_native_reference() {
        let mut slot = Frame::None;
        let mailbox = Mailbox::new(NonNull::from(&mut slot).cast(), OPERATIONS);
        let first: Frame = Some(Arc::new(1));
        let second: Frame = Some(Arc::new(2));
        mailbox.publish(ptr::from_ref(&first).cast());
        assert_eq!(Arc::strong_count(first.as_ref().unwrap()), 2);
        mailbox.publish(ptr::from_ref(&second).cast());
        assert_eq!(Arc::strong_count(first.as_ref().unwrap()), 1);
        assert_eq!(mailbox.status(), READY);

        let mut destination = Frame::None;
        assert!(mailbox.receive(ptr::from_mut(&mut destination).cast(), Duration::ZERO));
        assert_eq!(destination.as_deref(), Some(&2));
        assert_eq!(mailbox.status(), EMPTY);
        assert!(!mailbox.receive(ptr::from_mut(&mut destination).cast(), Duration::ZERO));

        mailbox.publish(ptr::from_ref(&first).cast());
        mailbox.discard();
        assert_eq!(mailbox.status(), EMPTY);
        assert_eq!(Arc::strong_count(first.as_ref().unwrap()), 1);
        mailbox.publish(ptr::from_ref(&first).cast());
        mailbox.stop();
        assert_eq!(Arc::strong_count(first.as_ref().unwrap()), 1);
        mailbox.publish(ptr::from_ref(&first).cast());
        assert_eq!(mailbox.status(), STOPPED);
        assert_eq!(Arc::strong_count(first.as_ref().unwrap()), 1);
    }

    #[test]
    fn a_reader_can_be_woken_by_publication_and_by_shutdown() {
        let mut slot = Frame::None;
        let mailbox = Mailbox::new(NonNull::from(&mut slot).cast(), OPERATIONS);
        thread::scope(|scope| {
            for frame in [Some(Arc::new(42_u64)), None] {
                let reader = scope.spawn(|| {
                    let mut received = Frame::None;
                    let ready = mailbox
                        .receive(ptr::from_mut(&mut received).cast(), Duration::from_secs(2));
                    assert_eq!(ready, received.is_some());
                    received
                });
                if frame.is_some() {
                    mailbox.publish(ptr::from_ref(&frame).cast());
                } else {
                    mailbox.stop();
                }
                assert_eq!(reader.join().unwrap(), frame);
            }
        });
    }
}
