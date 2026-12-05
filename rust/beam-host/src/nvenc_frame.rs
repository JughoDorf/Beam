use std::{ffi::c_void, ptr};

#[repr(C)]
struct MappedInput {
    resource: *mut c_void,
    format: u32,
}

#[repr(C)]
struct Bitstream {
    buffer: *mut c_void,
    data: *const u8,
    size: usize,
    index: u64,
    idr: bool,
}

type Release = unsafe extern "C" fn(*mut c_void, *mut c_void);

#[repr(C)]
struct Operations {
    synchronize: unsafe extern "C" fn(*mut c_void) -> bool,
    map: unsafe extern "C" fn(*mut c_void, &mut MappedInput) -> bool,
    submit: unsafe extern "C" fn(*mut c_void, &MappedInput, u64, bool) -> bool,
    wait: unsafe extern "C" fn(*mut c_void, u64) -> bool,
    lock: unsafe extern "C" fn(*mut c_void, &mut Bitstream) -> bool,
    copy: unsafe extern "C" fn(*mut c_void, &Bitstream) -> bool,
    unlock: Release,
    unmap: Release,
}

struct Guard {
    context: *mut c_void,
    resource: *mut c_void,
    release: Release,
}

impl Drop for Guard {
    fn drop(&mut self) {
        unsafe { (self.release)(self.context, self.resource) };
    }
}

/// This transaction is synchronous and runs on the encoder owner thread.
/// The driver callbacks do not retain references or propagate exceptions.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_nvenc_run_frame(
    context: *mut c_void,
    ops: &Operations,
    index: u64,
    force_idr: bool,
) -> bool {
    if !unsafe { (ops.synchronize)(context) } {
        return false;
    }
    let mut input = MappedInput {
        resource: ptr::null_mut(),
        format: 0,
    };
    if !unsafe { (ops.map)(context, &mut input) } || input.resource.is_null() {
        return false;
    }
    let _input = Guard {
        context,
        resource: input.resource,
        release: ops.unmap,
    };
    if !unsafe { (ops.submit)(context, &input, index, force_idr) && (ops.wait)(context, index) } {
        return false;
    }

    let mut output = Bitstream {
        buffer: ptr::null_mut(),
        data: ptr::null(),
        size: 0,
        index: 0,
        idr: false,
    };
    if !unsafe { (ops.lock)(context, &mut output) } {
        return false;
    }
    let _output = Guard {
        context,
        resource: output.buffer,
        release: ops.unlock,
    };
    output.size > 0 && !output.data.is_null() && unsafe { (ops.copy)(context, &output) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    enum Stage {
        Sync,
        Map,
        Submit,
        Wait,
        Lock,
        Copy,
        Unlock,
        Unmap,
    }

    struct Driver {
        failed: Option<Stage>,
        stages: Vec<Stage>,
        arguments_match: bool,
    }

    static DATA: [u8; 3] = [1, 2, 3];
    const INPUT: *mut c_void = ptr::without_provenance_mut(1);
    const OUTPUT: *mut c_void = ptr::without_provenance_mut(2);

    impl Driver {
        fn visit(&mut self, stage: Stage) -> bool {
            self.stages.push(stage);
            self.failed != Some(stage)
        }
    }

    unsafe extern "C" fn synchronize(context: *mut c_void) -> bool {
        unsafe { &mut *context.cast::<Driver>() }.visit(Stage::Sync)
    }

    unsafe extern "C" fn map(context: *mut c_void, input: &mut MappedInput) -> bool {
        *input = MappedInput {
            resource: INPUT,
            format: 42,
        };
        unsafe { &mut *context.cast::<Driver>() }.visit(Stage::Map)
    }

    unsafe extern "C" fn submit(
        context: *mut c_void,
        input: &MappedInput,
        index: u64,
        idr: bool,
    ) -> bool {
        let driver = unsafe { &mut *context.cast::<Driver>() };
        driver.arguments_match &=
            input.resource == INPUT && input.format == 42 && index == 120 && idr;
        driver.visit(Stage::Submit)
    }

    unsafe extern "C" fn wait(context: *mut c_void, index: u64) -> bool {
        let driver = unsafe { &mut *context.cast::<Driver>() };
        driver.arguments_match &= index == 120;
        driver.visit(Stage::Wait)
    }

    unsafe extern "C" fn lock(context: *mut c_void, output: &mut Bitstream) -> bool {
        *output = Bitstream {
            buffer: OUTPUT,
            data: DATA.as_ptr(),
            size: DATA.len(),
            index: 120,
            idr: true,
        };
        unsafe { &mut *context.cast::<Driver>() }.visit(Stage::Lock)
    }

    unsafe extern "C" fn copy(context: *mut c_void, output: &Bitstream) -> bool {
        let driver = unsafe { &mut *context.cast::<Driver>() };
        driver.arguments_match &= output.buffer == OUTPUT
            && output.data == DATA.as_ptr()
            && output.size == DATA.len()
            && output.index == 120
            && output.idr;
        driver.visit(Stage::Copy)
    }

    unsafe extern "C" fn unlock(context: *mut c_void, output: *mut c_void) {
        let driver = unsafe { &mut *context.cast::<Driver>() };
        driver.arguments_match &= output == OUTPUT;
        driver.visit(Stage::Unlock);
    }

    unsafe extern "C" fn unmap(context: *mut c_void, input: *mut c_void) {
        let driver = unsafe { &mut *context.cast::<Driver>() };
        driver.arguments_match &= input == INPUT;
        driver.visit(Stage::Unmap);
    }

    #[test]
    fn releases_mapped_and_locked_resources_across_driver_failures() {
        use Stage::*;
        let ops = Operations {
            synchronize,
            map,
            submit,
            wait,
            lock,
            copy,
            unlock,
            unmap,
        };
        let cases: &[(Option<Stage>, &[Stage])] = &[
            (Some(Sync), &[Sync]),
            (Some(Map), &[Sync, Map]),
            (Some(Submit), &[Sync, Map, Submit, Unmap]),
            (Some(Wait), &[Sync, Map, Submit, Wait, Unmap]),
            (Some(Lock), &[Sync, Map, Submit, Wait, Lock, Unmap]),
            (
                Some(Copy),
                &[Sync, Map, Submit, Wait, Lock, Copy, Unlock, Unmap],
            ),
            (None, &[Sync, Map, Submit, Wait, Lock, Copy, Unlock, Unmap]),
        ];
        for &(failed, expected) in cases {
            let mut driver = Driver {
                failed,
                stages: Vec::new(),
                arguments_match: true,
            };
            let result =
                unsafe { beam_nvenc_run_frame(ptr::from_mut(&mut driver).cast(), &ops, 120, true) };
            assert_eq!(result, failed.is_none());
            assert_eq!(driver.stages, expected);
            assert!(driver.arguments_match);
        }
    }
}
