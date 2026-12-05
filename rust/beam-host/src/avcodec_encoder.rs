use std::{
    ffi::c_void,
    ptr::{self, NonNull},
};

#[repr(C)]
struct Codec {
    allocate_context: unsafe extern "C" fn(*const c_void) -> *mut c_void,
    free_context: unsafe extern "C" fn(*mut c_void),
    open: unsafe extern "C" fn(*mut c_void, *const c_void, *mut *mut c_void) -> i32,
    free_options: unsafe extern "C" fn(*mut c_void),
    send: unsafe extern "C" fn(*mut c_void, *const c_void) -> i32,
    receive: unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32,
    allocate: unsafe extern "C" fn() -> *mut c_void,
    free: unsafe extern "C" fn(*mut c_void),
    again: i32,
    eof: i32,
    no_memory: i32,
}

type Configure = unsafe extern "C" fn(*mut c_void, *mut c_void, *mut *mut c_void, bool) -> bool;
type Report = unsafe extern "C" fn(*mut c_void, i32, bool);
type Publish = unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32;

struct Options {
    value: *mut c_void,
    free: unsafe extern "C" fn(*mut c_void),
}

impl Drop for Options {
    fn drop(&mut self) {
        if !self.value.is_null() {
            unsafe { (self.free)(self.value) };
        }
    }
}

struct Encoder {
    codec: &'static Codec,
    context: NonNull<c_void>,
    spare: Option<NonNull<c_void>>,
    submitted: bool,
}

impl Encoder {
    fn spare(&mut self) -> Option<NonNull<c_void>> {
        if self.spare.is_none() {
            self.spare = NonNull::new(unsafe { (self.codec.allocate)() });
        }
        self.spare
    }

    unsafe fn drain(&mut self, sink: *mut c_void, publish: Publish) -> i32 {
        loop {
            let Some(packet) = self.spare() else {
                return self.codec.no_memory;
            };
            let status = unsafe { (self.codec.receive)(self.context.as_ptr(), packet.as_ptr()) };
            if status == self.codec.again || status == self.codec.eof {
                return 0;
            }
            if status != 0 {
                return status;
            }
            // The sink takes ownership even if it cannot publish this packet.
            self.spare = None;
            let status = unsafe { publish(sink, packet.as_ptr()) };
            if status != 0 {
                return status;
            }
        }
    }
}

impl Drop for Encoder {
    fn drop(&mut self) {
        let context = self.context.as_ptr();
        if self.submitted
            && unsafe { (self.codec.send)(context, ptr::null()) } == 0
            && let Some(packet) = self.spare()
        {
            while unsafe { (self.codec.receive)(context, packet.as_ptr()) } == 0 {}
        }
        if let Some(packet) = self.spare.take() {
            unsafe { (self.codec.free)(packet.as_ptr()) };
        }
        unsafe { (self.codec.free_context)(context) };
    }
}

#[repr(C)]
struct EncodeResult {
    send_error: i32,
    output_error: i32,
}

/// The function table and descriptor are owned by the native codec library.
/// The synchronous setup callback writes any dictionary it creates to options.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_avcodec_encoder_create(
    codec: &'static Codec,
    descriptor: *const c_void,
    user: *mut c_void,
    configure: Configure,
    report: Report,
    allow_fallback: bool,
) -> *mut Encoder {
    for fallback in [false, true] {
        let Some(context) = NonNull::new(unsafe { (codec.allocate_context)(descriptor) }) else {
            unsafe { report(user, codec.no_memory, false) };
            return ptr::null_mut();
        };
        let encoder = Encoder {
            codec,
            context,
            spare: None,
            submitted: false,
        };
        let mut options = Options {
            value: ptr::null_mut(),
            free: codec.free_options,
        };
        if !unsafe { configure(user, context.as_ptr(), &mut options.value, fallback) } {
            return ptr::null_mut();
        }
        let status = unsafe { (codec.open)(context.as_ptr(), descriptor, &mut options.value) };
        if status == 0 {
            return Box::into_raw(Box::new(encoder));
        }
        let retry = allow_fallback && !fallback;
        unsafe { report(user, status, retry) };
        if !retry {
            break;
        }
    }
    ptr::null_mut()
}

/// Borrows the native context for metadata and rate updates.
#[unsafe(no_mangle)]
extern "C" fn beam_avcodec_encoder_context(encoder: &Encoder) -> *mut c_void {
    encoder.context.as_ptr()
}

/// The caller lends a live frame for this synchronous call.
/// The sink takes ownership of all published packets, including on failure.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_avcodec_encoder_encode(
    encoder: &mut Encoder,
    frame: *const c_void,
    sink: *mut c_void,
    publish: Publish,
) -> EncodeResult {
    let send_error = unsafe { (encoder.codec.send)(encoder.context.as_ptr(), frame) };
    let output_error = if send_error < 0 {
        0
    } else {
        encoder.submitted = true;
        unsafe { encoder.drain(sink, publish) }
    };
    EncodeResult {
        send_error,
        output_error,
    }
}

/// Flushes and frees the handle before the caller destroys its video device.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_avcodec_encoder_free(encoder: *mut Encoder) {
    drop(unsafe { Box::from_raw(encoder) });
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        cell::{Cell, RefCell},
        collections::VecDeque,
    };

    const AGAIN: i32 = -11;
    const EOF: i32 = -100;
    const NO_MEMORY: i32 = -12;

    thread_local! {
        static ALLOCATED: Cell<u32> = const { Cell::new(0) };
        static FREED: Cell<u32> = const { Cell::new(0) };
        static CLOSED: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) };
        static FREED_OPTIONS: Cell<u32> = const { Cell::new(0) };
    }

    #[derive(Default)]
    struct Context {
        receive: VecDeque<i32>,
        send_error: i32,
        flushes: u32,
        published: u32,
        publish_error: i32,
        open_error: i32,
    }

    #[derive(Default)]
    struct Setup {
        open_errors: VecDeque<i32>,
        attempts: Vec<bool>,
        reports: Vec<(i32, bool)>,
        fail_configuration: bool,
    }

    unsafe extern "C" fn allocate_context(_: *const c_void) -> *mut c_void {
        Box::into_raw(Box::<Context>::default()).cast()
    }

    unsafe extern "C" fn free_context(context: *mut c_void) {
        let context = unsafe { Box::from_raw(context.cast::<Context>()) };
        CLOSED.with_borrow_mut(|closed| closed.push(context.flushes));
    }

    unsafe extern "C" fn open(context: *mut c_void, _: *const c_void, _: *mut *mut c_void) -> i32 {
        unsafe { (*context.cast::<Context>()).open_error }
    }

    unsafe extern "C" fn free_options(options: *mut c_void) {
        drop(unsafe { Box::from_raw(options.cast::<u8>()) });
        FREED_OPTIONS.set(FREED_OPTIONS.get() + 1);
    }

    unsafe extern "C" fn configure(
        user: *mut c_void,
        context: *mut c_void,
        options: *mut *mut c_void,
        fallback: bool,
    ) -> bool {
        let setup = unsafe { &mut *user.cast::<Setup>() };
        setup.attempts.push(fallback);
        unsafe {
            (*context.cast::<Context>()).open_error = setup.open_errors.pop_front().unwrap_or(0);
            *options = Box::into_raw(Box::new(0_u8)).cast();
        }
        !setup.fail_configuration
    }

    unsafe extern "C" fn report(user: *mut c_void, status: i32, retry: bool) {
        unsafe { &mut *user.cast::<Setup>() }
            .reports
            .push((status, retry));
    }

    unsafe extern "C" fn send(context: *mut c_void, frame: *const c_void) -> i32 {
        let context = unsafe { &mut *context.cast::<Context>() };
        context.flushes += u32::from(frame.is_null());
        context.send_error
    }

    unsafe extern "C" fn receive(context: *mut c_void, _: *mut c_void) -> i32 {
        let context = unsafe { &mut *context.cast::<Context>() };
        context.receive.pop_front().unwrap_or(AGAIN)
    }

    unsafe extern "C" fn allocate() -> *mut c_void {
        ALLOCATED.set(ALLOCATED.get() + 1);
        Box::into_raw(Box::new(0_u8)).cast()
    }

    unsafe extern "C" fn free(packet: *mut c_void) {
        FREED.set(FREED.get() + 1);
        drop(unsafe { Box::from_raw(packet.cast::<u8>()) });
    }

    unsafe extern "C" fn publish(sink: *mut c_void, packet: *mut c_void) -> i32 {
        let context = unsafe { &mut *sink.cast::<Context>() };
        context.published += 1;
        unsafe { free(packet) };
        context.publish_error
    }

    static CODEC: Codec = Codec {
        allocate_context,
        free_context,
        open,
        free_options,
        send,
        receive,
        allocate,
        free,
        again: AGAIN,
        eof: EOF,
        no_memory: NO_MEMORY,
    };

    fn create(setup: &mut Setup) -> *mut Encoder {
        unsafe {
            beam_avcodec_encoder_create(
                &CODEC,
                ptr::null(),
                ptr::from_mut(setup).cast(),
                configure,
                report,
                true,
            )
        }
    }

    #[test]
    fn recreates_the_context_for_fallback_and_reclaims_options_on_all_paths() {
        let mut setup = Setup {
            open_errors: [-22, 0].into(),
            ..Setup::default()
        };
        let encoder = create(&mut setup);
        assert!(!encoder.is_null());
        assert_eq!(setup.attempts, [false, true]);
        assert_eq!(setup.reports, [(-22, true)]);
        assert_eq!(FREED_OPTIONS.get(), 2);
        CLOSED.with_borrow(|closed| assert_eq!(closed, &[0]));
        unsafe { beam_avcodec_encoder_free(encoder) };

        let mut setup = Setup {
            fail_configuration: true,
            ..Setup::default()
        };
        assert!(create(&mut setup).is_null());
        assert_eq!(setup.attempts, [false]);
        assert_eq!(FREED_OPTIONS.get(), 3);
        CLOSED.with_borrow(|closed| assert_eq!(closed, &[0, 0, 0]));
    }

    #[test]
    fn reuses_the_spare_and_transfers_only_completed_packets() {
        let mut setup = Setup::default();
        let handle = create(&mut setup);
        let encoder = unsafe { handle.as_mut() }.unwrap();
        let raw = beam_avcodec_encoder_context(encoder);
        let state = raw.cast::<Context>();
        let frame = &1_u8;

        for (answers, count) in [([0, 0, AGAIN], 2), ([0, AGAIN, AGAIN], 3)] {
            unsafe { (*state).receive = answers.into() };
            let result = unsafe {
                beam_avcodec_encoder_encode(encoder, ptr::from_ref(frame).cast(), raw, publish)
            };
            assert_eq!(result.send_error, 0);
            assert_eq!(result.output_error, 0);
            assert_eq!(unsafe { (*state).published }, count);
            assert_eq!(ALLOCATED.get(), count + 1);
        }

        unsafe { (*state).send_error = NO_MEMORY };
        let result = unsafe {
            beam_avcodec_encoder_encode(encoder, ptr::from_ref(frame).cast(), raw, publish)
        };
        assert_eq!((result.send_error, result.output_error), (NO_MEMORY, 0));

        unsafe {
            (*state).send_error = 0;
            (*state).receive = [0, AGAIN].into();
            (*state).publish_error = NO_MEMORY;
        }
        let result = unsafe {
            beam_avcodec_encoder_encode(encoder, ptr::from_ref(frame).cast(), raw, publish)
        };
        assert_eq!((result.send_error, result.output_error), (0, NO_MEMORY));
        assert_eq!(unsafe { (*state).published }, 4);
        unsafe {
            (*state).receive = [0, 0, EOF].into();
            beam_avcodec_encoder_free(handle);
        }
        CLOSED.with_borrow(|closed| assert_eq!(closed, &[1]));
        assert_eq!(FREED.get(), ALLOCATED.get());
    }
}
