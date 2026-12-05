use crate::{
    capture_registry::{CaptureRegistry, CreateForMonitor, Lease},
    capture_target::{
        CaptureTarget, beam_capture_target_bind, beam_capture_target_opened,
        beam_capture_target_revision, beam_capture_target_unbind,
    },
};
use std::{ffi::c_void, ptr};

const WAIT_MS: u32 = 20;
const DISPLAY_READY: u8 = 1;
const DISPLAY_ENDED: u8 = 2;
const ENCODE_FINISHED: u8 = 0;
const ENCODE_FAILED: u8 = 1;

#[repr(C)]
struct Callbacks {
    stopping: unsafe extern "C" fn(*mut c_void) -> bool,
    begin: unsafe extern "C" fn(*mut c_void) -> bool,
    interrupt: unsafe extern "C" fn(*mut c_void),
    finish: unsafe extern "C" fn(*mut c_void),
    create_source: CreateForMonitor,
    destroy_source: unsafe extern "C" fn(*mut c_void),
    attach: unsafe extern "C" fn(*mut c_void, *mut c_void) -> bool,
    active: unsafe extern "C" fn(*mut c_void) -> bool,
    wait_display: unsafe extern "C" fn(*mut c_void, u32) -> u8,
    encode: unsafe extern "C" fn(*mut c_void, &mut i32) -> u8,
    source_ready: unsafe extern "C" fn(*mut c_void) -> bool,
}

struct Binding<'a> {
    context: *mut c_void,
    callbacks: &'a Callbacks,
    target: Option<&'a CaptureTarget>,
    bound: bool,
}

impl Drop for Binding<'_> {
    fn drop(&mut self) {
        if self.bound {
            beam_capture_target_unbind(self.target.expect("bound capture target"));
        }
        unsafe { (self.callbacks.finish)(self.context) };
    }
}

unsafe extern "C" fn borrowed_context(_: *mut c_void) {}

struct Session<'a> {
    context: *mut c_void,
    callbacks: &'a Callbacks,
    registry: &'a CaptureRegistry,
    target: Option<&'a CaptureTarget>,
    frame: i32,
}

impl<'a> Session<'a> {
    fn current(&self, revision: u64) -> bool {
        self.target
            .is_none_or(|target| beam_capture_target_revision(target) == revision)
    }

    fn running(&self) -> bool {
        !unsafe { (self.callbacks.stopping)(self.context) }
    }

    fn run(&mut self) {
        while self.running() {
            let (monitor, revision) = self.target.map(CaptureTarget::snapshot).unwrap_or_default();
            if !self.encode_binding(&monitor, revision) || self.current(revision) {
                return;
            }
        }
    }

    // Returns true if the caller should check for a newer target.
    fn encode_binding(&mut self, monitor: &[u8], revision: u64) -> bool {
        if !unsafe { (self.callbacks.begin)(self.context) } {
            return false;
        }
        // Drop the binding before its source lease. Native teardown must
        // release the display and image references before the last lease joins.
        let lease: Option<Lease<'_>>;
        let mut binding = Binding {
            context: self.context,
            callbacks: self.callbacks,
            target: self.target,
            bound: false,
        };
        let source = if let Some(target) = self.target {
            binding.bound = unsafe {
                beam_capture_target_bind(
                    target,
                    revision,
                    self.context,
                    self.callbacks.interrupt,
                    borrowed_context,
                )
            };
            if !binding.bound {
                return true;
            }
            lease = unsafe {
                self.registry.lease(
                    monitor,
                    self.context,
                    self.callbacks.create_source,
                    self.callbacks.destroy_source,
                    || self.running() && self.current(revision),
                )
            };
            let Some(source) = &lease else {
                return true;
            };
            source.source()
        } else {
            ptr::null_mut()
        };
        if !self.running()
            || !self.current(revision)
            || !unsafe { (self.callbacks.attach)(self.context, source) }
        {
            return true;
        }

        while self.running() && unsafe { (self.callbacks.active)(self.context) } {
            match unsafe { (self.callbacks.wait_display)(self.context, WAIT_MS) } {
                DISPLAY_READY => {}
                DISPLAY_ENDED => break,
                _ => continue,
            }
            if !self.running()
                || !unsafe { (self.callbacks.active)(self.context) }
                || self
                    .target
                    .is_some_and(|target| !beam_capture_target_opened(target, revision))
            {
                break;
            }
            match unsafe { (self.callbacks.encode)(self.context, &mut self.frame) } {
                ENCODE_FINISHED => {}
                ENCODE_FAILED => {
                    if unsafe {
                        (self.callbacks.active)(self.context)
                            && (self.callbacks.source_ready)(self.context)
                    } {
                        return false;
                    }
                }
                _ => return false,
            }
        }
        true
    }
}

/// The native thread owns one session for the entire call. Interrupts may
/// arrive on another thread, but unbind runs before native resources are reset.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_capture_session_run(
    context: *mut c_void,
    callbacks: &Callbacks,
    registry: &CaptureRegistry,
    target: *const CaptureTarget,
) {
    Session {
        context,
        callbacks,
        registry,
        target: unsafe { target.as_ref() },
        frame: 1,
    }
    .run();
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::capture_target::{beam_capture_target_create, beam_capture_target_request};
    use std::{
        cell::{Cell, RefCell},
        slice,
    };

    struct Driver {
        target: Box<CaptureTarget>,
        switch_on_open: bool,
        attached: Cell<bool>,
        stopping: Cell<bool>,
        interrupted: Cell<bool>,
        frames: RefCell<Vec<i32>>,
        steps: RefCell<Vec<&'static str>>,
    }

    impl Driver {
        fn run(switch_on_open: bool) -> (Vec<i32>, Vec<&'static str>) {
            let first = b"first";
            let driver = Self {
                target: unsafe {
                    Box::from_raw(beam_capture_target_create(first.as_ptr(), first.len()))
                },
                switch_on_open,
                attached: Cell::new(false),
                stopping: Cell::new(false),
                interrupted: Cell::new(false),
                frames: RefCell::default(),
                steps: RefCell::default(),
            };
            let registry = CaptureRegistry::default();
            unsafe {
                beam_capture_session_run(
                    ptr::from_ref(&driver).cast_mut().cast(),
                    &Self::CALLBACKS,
                    &registry,
                    driver.target.as_ref(),
                );
            }
            (driver.frames.into_inner(), driver.steps.into_inner())
        }

        unsafe fn get<'a>(context: *mut c_void) -> &'a Self {
            unsafe { &*context.cast::<Self>() }
        }

        fn switch(&self) {
            let second = b"second";
            unsafe { beam_capture_target_request(&self.target, second.as_ptr(), second.len()) };
        }

        fn step(&self, step: &'static str) {
            self.steps.borrow_mut().push(step);
        }

        const CALLBACKS: Callbacks = {
            unsafe extern "C" fn stopping(context: *mut c_void) -> bool {
                unsafe { Driver::get(context) }.stopping.get()
            }
            unsafe extern "C" fn begin(context: *mut c_void) -> bool {
                let driver = unsafe { Driver::get(context) };
                driver.interrupted.set(false);
                driver.step("begin");
                true
            }
            unsafe extern "C" fn interrupt(context: *mut c_void) {
                let driver = unsafe { Driver::get(context) };
                driver.interrupted.set(true);
                driver.step("interrupt");
            }
            unsafe extern "C" fn finish(context: *mut c_void) {
                let driver = unsafe { Driver::get(context) };
                driver.attached.set(false);
                driver.step("finish");
            }
            unsafe extern "C" fn create(
                context: *mut c_void,
                name: *const u8,
                size: usize,
            ) -> *mut c_void {
                let driver = unsafe { Driver::get(context) };
                let first = unsafe { slice::from_raw_parts(name, size) } == b"first";
                driver.step(if first { "open first" } else { "open second" });
                if first && driver.switch_on_open {
                    driver.switch();
                }
                Box::into_raw(Box::new(context)).cast()
            }
            unsafe extern "C" fn destroy(source: *mut c_void) {
                let context = unsafe { Box::from_raw(source.cast::<*mut c_void>()) };
                let driver = unsafe { Driver::get(*context) };
                driver.step(if driver.attached.get() {
                    "destroy attached"
                } else {
                    "destroy"
                });
            }
            unsafe extern "C" fn attach(context: *mut c_void, _: *mut c_void) -> bool {
                let driver = unsafe { Driver::get(context) };
                driver.attached.set(true);
                driver.step("attach");
                true
            }
            unsafe extern "C" fn active(context: *mut c_void) -> bool {
                !unsafe { Driver::get(context) }.interrupted.get()
            }
            unsafe extern "C" fn display(_: *mut c_void, _: u32) -> u8 {
                DISPLAY_READY
            }
            unsafe extern "C" fn encode(context: *mut c_void, frame: &mut i32) -> u8 {
                let driver = unsafe { Driver::get(context) };
                driver.frames.borrow_mut().push(*frame);
                driver.step("encode");
                if *frame == 2 || driver.switch_on_open {
                    driver.stopping.set(true);
                } else {
                    driver.switch();
                }
                *frame += 1;
                ENCODE_FINISHED
            }
            unsafe extern "C" fn ready(_: *mut c_void) -> bool {
                true
            }
            Callbacks {
                stopping,
                begin,
                interrupt,
                finish,
                create_source: create,
                destroy_source: destroy,
                attach,
                active,
                wait_display: display,
                encode,
                source_ready: ready,
            }
        };
    }

    #[test]
    fn a_target_superseded_during_open_never_attaches() {
        let (frames, steps) = Driver::run(true);
        assert_eq!(frames, [1]);
        assert_eq!(
            steps,
            [
                "begin",
                "open first",
                "interrupt",
                "finish",
                "destroy",
                "begin",
                "open second",
                "attach",
                "encode",
                "finish",
                "destroy",
            ]
        );
    }

    #[test]
    fn changing_the_target_releases_the_old_binding_and_keeps_the_frame_number() {
        let (frames, steps) = Driver::run(false);
        assert_eq!(frames, [1, 2]);
        assert_eq!(
            steps,
            [
                "begin",
                "open first",
                "attach",
                "encode",
                "interrupt",
                "finish",
                "destroy",
                "begin",
                "open second",
                "attach",
                "encode",
                "finish",
                "destroy",
            ]
        );
    }
}
