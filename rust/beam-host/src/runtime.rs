use std::{
    ffi::{c_char, c_int, c_void},
    ptr::NonNull,
    thread::{self, JoinHandle},
};

type Operation = unsafe extern "C" fn(*mut c_void);
type Service = unsafe extern "C" fn() -> bool;
type Register = unsafe extern "C" fn() -> *mut c_void;
type Release = unsafe extern "C" fn(*mut c_void);

#[repr(C)]
struct Operations {
    create: Register,
    destroy: Release,
    configure: unsafe extern "C" fn(*mut c_void, c_int, *mut *mut c_char, *mut c_int) -> bool,
    prepare_platform: Operation,
    prepare_protocol: unsafe extern "C" fn() -> bool,
    stopping: unsafe extern "C" fn(*mut c_void) -> bool,
    request_shutdown: Operation,
    wait_for_shutdown: Operation,
    finish: Operation,
    exit_code: unsafe extern "C" fn() -> c_int,
    registration_flags: unsafe extern "C" fn() -> u32,
    publish: Register,
    map_ports: Register,
    release_registration: Release,
    control: Service,
    web: Service,
    rtsp: Service,
    stop_rtsp: unsafe extern "C" fn(),
}

struct Registration {
    handle: *mut c_void,
    release: Release,
}

struct NativeHost {
    context: NonNull<c_void>,
    destroy: Release,
}

impl Drop for NativeHost {
    fn drop(&mut self) {
        unsafe { (self.destroy)(self.context.as_ptr()) };
    }
}

// The native API transfers sole ownership of its registration to the main
// thread. Registration and release are already called on different threads.
unsafe impl Send for Registration {}

impl Drop for Registration {
    fn drop(&mut self) {
        if !self.handle.is_null() {
            unsafe { (self.release)(self.handle) };
        }
    }
}

fn join<T>(worker: JoinHandle<T>) -> Option<T> {
    let name = worker.thread().name().unwrap_or("Beam worker").to_owned();
    worker
        .join()
        .map_err(|_| eprintln!("{name} panicked during shutdown"))
        .ok()
}

fn register(name: &str, register: Register, release: Release) -> Option<JoinHandle<Registration>> {
    match thread::Builder::new()
        .name(name.into())
        .spawn(move || Registration {
            handle: unsafe { register() },
            release,
        }) {
        Ok(worker) => Some(worker),
        Err(error) => {
            eprintln!("Could not start {name}: {error}");
            None
        }
    }
}

fn serve(context: *mut c_void, host: &Operations) -> c_int {
    let release = host.release_registration;
    let flags = unsafe { (host.registration_flags)() };
    let discovery = (flags & 1 != 0)
        .then(|| register("Beam discovery", host.publish, release))
        .flatten();
    let port_mapping = (flags & 2 != 0)
        .then(|| register("Beam UPnP", host.map_ports, release))
        .flatten();

    let mut workers = Vec::with_capacity(3);
    let mut failed = false;
    for (name, service) in [
        ("Beam control", host.control),
        ("Beam web", host.web),
        ("Beam RTSP", host.rtsp),
    ] {
        if unsafe { (host.stopping)(context) } {
            break;
        }
        match thread::Builder::new()
            .name(name.into())
            .spawn(move || unsafe { service() })
        {
            Ok(worker) => workers.push(worker),
            Err(error) => {
                eprintln!("Could not start {name}: {error}");
                failed = true;
                unsafe { (host.request_shutdown)(context) };
                break;
            }
        }
    }
    if workers.len() == 3 && !unsafe { (host.stopping)(context) } {
        unsafe { (host.wait_for_shutdown)(context) };
    }
    unsafe { (host.stop_rtsp)() };
    for worker in workers {
        failed |= join(worker) != Some(true);
    }
    unsafe { (host.finish)(context) };
    // Release native discovery and mapping in reverse acquisition order while
    // platform libraries and logging remain initialized.
    drop(port_mapping.map(join));
    drop(discovery.map(join));
    let exit_code = unsafe { (host.exit_code)() };
    if failed && exit_code == 0 {
        -1
    } else {
        exit_code
    }
}

/// The CRT arguments and operation table must remain live for this call.
unsafe fn run(argc: c_int, argv: *mut *mut c_char, operations: &Operations) -> c_int {
    #[cfg(windows)]
    if argc == 1 {
        let result = std::env::current_exe().and_then(|path| {
            let directory = path
                .parent()
                .ok_or_else(|| std::io::Error::other("Beam Server has no executable directory"))?;
            std::env::set_current_dir(directory)
        });
        if let Err(error) = result {
            eprintln!("Beam Server: {error}");
            return 1;
        }
    }
    let Some(context) = NonNull::new(unsafe { (operations.create)() }) else {
        eprintln!("Beam Server: could not allocate host state");
        return 1;
    };
    let host = NativeHost {
        context,
        destroy: operations.destroy,
    };
    let context = host.context.as_ptr();
    let mut code = 0;
    if !unsafe { (operations.configure)(context, argc, argv, &mut code) } {
        return code;
    }
    unsafe { (operations.prepare_platform)(context) };
    if !unsafe { (operations.prepare_protocol)() } {
        unsafe { (operations.finish)(context) };
        return -1;
    }
    serve(context, operations)
}

#[cfg(all(windows, target_env = "gnu", not(test)))]
unsafe extern "C" {
    fn beam_native_host_operations() -> &'static Operations;
}

/// MinGW's CRT calls main after initializing native globals. The legacy
/// target has its own C++ main and does not link the Rust host library.
#[cfg(all(windows, target_env = "gnu", not(test)))]
#[unsafe(export_name = "main")]
unsafe extern "C" fn beam_host_main(argc: c_int, argv: *mut *mut c_char) -> c_int {
    unsafe { run(argc, argv, beam_native_host_operations()) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{ptr, sync::Mutex};

    static EVENTS: Mutex<Vec<&'static str>> = Mutex::new(Vec::new());

    unsafe extern "C" fn create() -> *mut c_void {
        EVENTS.lock().unwrap().push("create");
        Box::into_raw(Box::new(0_u8)).cast()
    }

    unsafe extern "C" fn destroy(context: *mut c_void) {
        drop(unsafe { Box::from_raw(context.cast::<u8>()) });
        EVENTS.lock().unwrap().push("destroy");
    }

    unsafe extern "C" fn configure(
        _: *mut c_void,
        argc: c_int,
        _: *mut *mut c_char,
        code: *mut c_int,
    ) -> bool {
        EVENTS.lock().unwrap().push("configure");
        unsafe { *code = 7 };
        argc == 3
    }

    unsafe extern "C" fn prepare(_: *mut c_void) {
        EVENTS.lock().unwrap().push("prepare");
    }

    unsafe extern "C" fn unavailable() -> bool {
        EVENTS.lock().unwrap().push("protocol");
        false
    }

    unsafe extern "C" fn finish(_: *mut c_void) {
        EVENTS.lock().unwrap().push("finish");
    }

    unsafe extern "C" fn stopping(_: *mut c_void) -> bool {
        true
    }

    unsafe extern "C" fn exit_code() -> c_int {
        0
    }

    unsafe extern "C" fn no_registrations() -> u32 {
        0
    }

    #[test]
    fn panicking_worker_does_not_abort_shutdown() {
        let worker = thread::spawn(|| panic!("fixture worker"));
        assert!(join(worker).is_none());
    }

    unsafe extern "C" fn registration() -> *mut c_void {
        ptr::null_mut()
    }

    unsafe extern "C" fn stop_rtsp() {
        EVENTS.lock().unwrap().push("stop_rtsp");
    }

    #[test]
    fn owns_native_context_for_commands_and_partial_startup() {
        let operations = Operations {
            create,
            destroy,
            configure,
            prepare_platform: prepare,
            prepare_protocol: unavailable,
            stopping,
            request_shutdown: prepare,
            wait_for_shutdown: prepare,
            finish,
            exit_code,
            registration_flags: no_registrations,
            publish: registration,
            map_ports: registration,
            release_registration: finish,
            control: unavailable,
            web: unavailable,
            rtsp: unavailable,
            stop_rtsp,
        };
        let mut argv = [ptr::null_mut(); 4];
        assert_eq!(unsafe { run(2, argv.as_mut_ptr(), &operations) }, 7);
        assert_eq!(
            std::mem::take(&mut *EVENTS.lock().unwrap()),
            ["create", "configure", "destroy"]
        );
        assert_eq!(unsafe { run(3, argv.as_mut_ptr(), &operations) }, -1);
        assert_eq!(
            std::mem::take(&mut *EVENTS.lock().unwrap()),
            [
                "create",
                "configure",
                "prepare",
                "protocol",
                "finish",
                "destroy"
            ]
        );
    }
}
