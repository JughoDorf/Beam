use std::{
    collections::HashMap,
    ffi::c_void,
    ptr::{self, NonNull},
    slice,
    sync::{Condvar, Mutex},
    time::Duration,
};

type Create = unsafe extern "C" fn(*mut c_void) -> *mut c_void;
type Destroy = unsafe extern "C" fn(*mut c_void);

struct Source {
    pointer: NonNull<c_void>,
    destroy: Destroy,
}

// The bridge supplies a source whose ownership may move between video threads.
// Rust never reads the native object through this pointer.
unsafe impl Send for Source {}

impl Drop for Source {
    fn drop(&mut self) {
        unsafe { (self.destroy)(self.pointer.as_ptr()) };
    }
}

enum Entry {
    Opening,
    Running { source: Source, leases: usize },
    Closing,
}

#[derive(Default)]
pub struct CaptureRegistry {
    monitors: Mutex<HashMap<Vec<u8>, Entry>>,
    changed: Condvar,
}

impl CaptureRegistry {
    fn acquire(
        &self,
        monitor: &[u8],
        create: impl FnOnce() -> Option<Source>,
        active: impl Fn() -> bool,
    ) -> *mut c_void {
        let mut monitors = self.monitors.lock().expect("capture registry");
        loop {
            if !active() {
                return ptr::null_mut();
            }
            match monitors.get_mut(monitor) {
                Some(Entry::Running { source, leases }) => {
                    *leases += 1;
                    return source.pointer.as_ptr();
                }
                Some(Entry::Opening | Entry::Closing) => {
                    (monitors, _) = self
                        .changed
                        .wait_timeout(monitors, Duration::from_millis(20))
                        .expect("capture registry");
                }
                None => {
                    monitors.insert(monitor.to_vec(), Entry::Opening);
                    break;
                }
            }
        }
        drop(monitors);
        // Opening and joining a capture can block in the display backend.
        // Other monitors can start or stop while that happens.
        let source = create();
        let mut monitors = self.monitors.lock().expect("capture registry");
        let pointer = if let Some(source) = source {
            let pointer = source.pointer.as_ptr();
            *monitors.get_mut(monitor).expect("opening capture") =
                Entry::Running { source, leases: 1 };
            pointer
        } else {
            monitors.remove(monitor);
            ptr::null_mut()
        };
        drop(monitors);
        self.changed.notify_all();
        pointer
    }

    fn release(&self, monitor: &[u8]) {
        let mut monitors = self.monitors.lock().expect("capture registry");
        let Some(entry) = monitors.get_mut(monitor) else {
            return;
        };
        let Entry::Running { leases, .. } = entry else {
            return;
        };
        *leases -= 1;
        if *leases != 0 {
            return;
        }
        let closing = std::mem::replace(entry, Entry::Closing);
        drop(monitors);
        drop(closing);
        self.monitors
            .lock()
            .expect("capture registry")
            .remove(monitor);
        self.changed.notify_all();
    }

    // Both native callbacks must preserve the registry's source ownership
    // contract. The predicate must not enter the registry again.
    pub(super) unsafe fn lease<'a>(
        &'a self,
        monitor: &'a [u8],
        context: *mut c_void,
        create: CreateForMonitor,
        destroy: Destroy,
        active: impl Fn() -> bool,
    ) -> Option<Lease<'a>> {
        let pointer = self.acquire(
            monitor,
            || {
                let pointer =
                    NonNull::new(unsafe { create(context, monitor.as_ptr(), monitor.len()) })?;
                Some(Source { pointer, destroy })
            },
            active,
        );
        NonNull::new(pointer).map(|pointer| Lease {
            registry: self,
            monitor,
            pointer,
        })
    }
}

pub(super) type CreateForMonitor =
    unsafe extern "C" fn(*mut c_void, *const u8, usize) -> *mut c_void;

pub(super) struct Lease<'a> {
    registry: &'a CaptureRegistry,
    monitor: &'a [u8],
    pointer: NonNull<c_void>,
}

impl Lease<'_> {
    pub(super) fn source(&self) -> *mut c_void {
        self.pointer.as_ptr()
    }
}

impl Drop for Lease<'_> {
    fn drop(&mut self) {
        self.registry.release(self.monitor);
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_registry_create() -> *mut CaptureRegistry {
    Box::into_raw(Box::new(CaptureRegistry::default()))
}

/// # Safety
/// The registry must come from `beam_capture_registry_create`. All leases and
/// concurrent calls must have ended.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_registry_free(registry: *mut CaptureRegistry) {
    drop(unsafe { Box::from_raw(registry) });
}

/// # Safety
/// The name span and callback context must live for this call. Callbacks must
/// never unwind across the ABI. On success the source is owned by the registry
/// and may be borrowed by the caller until it releases this lease.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_registry_acquire(
    registry: &CaptureRegistry,
    monitor: *const u8,
    len: usize,
    context: *mut c_void,
    create: Create,
    destroy: Destroy,
) -> *mut c_void {
    let monitor = unsafe { slice::from_raw_parts(monitor, len) };
    registry.acquire(
        monitor,
        || {
            let pointer = NonNull::new(unsafe { create(context) })?;
            Some(Source { pointer, destroy })
        },
        || true,
    )
}

/// # Safety
/// The name span must live for this call, which consumes one successful
/// acquisition for the same registry and monitor.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_registry_release(
    registry: &CaptureRegistry,
    monitor: *const u8,
    len: usize,
) {
    registry.release(unsafe { slice::from_raw_parts(monitor, len) });
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    #[test]
    fn waiting_for_a_closing_source_can_be_cancelled() {
        let registry = CaptureRegistry::default();
        let monitor = b"closing monitor";
        registry
            .monitors
            .lock()
            .unwrap()
            .insert(monitor.to_vec(), Entry::Closing);
        let first = Cell::new(true);
        let source = registry.acquire(
            monitor,
            || panic!("cancelled acquisition cannot create a source"),
            || first.replace(false),
        );
        assert!(source.is_null());
        assert!(matches!(
            registry.monitors.lock().unwrap().get(monitor.as_slice()),
            Some(Entry::Closing)
        ));
    }
}
