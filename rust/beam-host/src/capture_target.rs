use std::{ffi::c_void, slice, sync::Mutex};

type Visit = unsafe extern "C" fn(*mut c_void, *const u8, usize);
type Callback = unsafe extern "C" fn(*mut c_void);

struct Subscription {
    context: *mut c_void,
    interrupt: Callback,
    destroy: Callback,
}

// The native bridge allocates a notification which is safe to call or destroy
// on the session or capture thread. The target serializes those calls.
unsafe impl Send for Subscription {}

impl Drop for Subscription {
    fn drop(&mut self) {
        unsafe { (self.destroy)(self.context) };
    }
}

#[derive(Default)]
struct Selection {
    requested: Vec<u8>,
    active: Vec<u8>,
    revision: u64,
    subscription: Option<Subscription>,
}

pub struct CaptureTarget(Mutex<Selection>);

impl CaptureTarget {
    pub(super) fn snapshot(&self) -> (Vec<u8>, u64) {
        let state = self.0.lock().expect("capture target");
        (state.requested.clone(), state.revision)
    }
}

/// # Safety
/// The name is a readable byte span for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_target_create(
    name: *const u8,
    len: usize,
) -> *mut CaptureTarget {
    let requested = unsafe { slice::from_raw_parts(name, len) }.to_vec();
    Box::into_raw(Box::new(CaptureTarget(Mutex::new(Selection {
        requested,
        ..Selection::default()
    }))))
}

/// # Safety
/// The target was created by `beam_capture_target_create`. No calls may use it
/// concurrently with or after destruction.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_target_free(target: *mut CaptureTarget) {
    drop(unsafe { Box::from_raw(target) });
}

/// # Safety
/// The visitor may copy the name during the call. It must not unwind or call
/// this target again.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_target_read(
    target: &CaptureTarget,
    active: bool,
    context: *mut c_void,
    visit: Visit,
) -> u64 {
    let state = target.0.lock().expect("capture target");
    let name = if active {
        &state.active
    } else {
        &state.requested
    };
    unsafe { visit(context, name.as_ptr(), name.len()) };
    state.revision
}

/// # Safety
/// The name is a readable byte span for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_target_request(
    target: &CaptureTarget,
    name: *const u8,
    len: usize,
) {
    let name = unsafe { slice::from_raw_parts(name, len) };
    let mut state = target.0.lock().expect("capture target");
    if state.requested == name {
        return;
    }
    state.requested.clear();
    state.requested.extend_from_slice(name);
    state.revision = state.revision.wrapping_add(1);
    if let Some(subscription) = &state.subscription {
        unsafe { (subscription.interrupt)(subscription.context) };
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_target_revision(target: &CaptureTarget) -> u64 {
    target.0.lock().expect("capture target").revision
}

/// # Safety
/// Transfers ownership of context, even on a stale revision. Both callbacks
/// must be thread-safe, must not unwind, and must not reenter this target.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_capture_target_bind(
    target: &CaptureTarget,
    revision: u64,
    context: *mut c_void,
    interrupt: Callback,
    destroy: Callback,
) -> bool {
    let new = Subscription {
        context,
        interrupt,
        destroy,
    };
    let mut state = target.0.lock().expect("capture target");
    if state.revision != revision {
        return false;
    }
    let old = state.subscription.replace(new);
    drop(state);
    drop(old);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_target_opened(target: &CaptureTarget, revision: u64) -> bool {
    let mut state = target.0.lock().expect("capture target");
    if state.revision != revision {
        return false;
    }
    let Selection {
        requested, active, ..
    } = &mut *state;
    active.clone_from(requested);
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_capture_target_unbind(target: &CaptureTarget) {
    let mut state = target.0.lock().expect("capture target");
    state.active.clear();
    let old = state.subscription.take();
    drop(state);
    drop(old);
}
