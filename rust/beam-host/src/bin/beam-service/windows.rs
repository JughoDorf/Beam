use std::{
    env,
    ffi::{OsStr, c_void},
    io,
    mem::size_of,
    os::windows::{
        ffi::OsStrExt,
        io::{AsRawHandle, FromRawHandle, OwnedHandle},
    },
    path::{Path, PathBuf},
    ptr::{null, null_mut},
    sync::{Mutex, MutexGuard, OnceLock, PoisonError},
};

use windows_sys::{
    Win32::{
        Foundation::{
            ERROR_CALL_NOT_IMPLEMENTED, ERROR_INVALID_HANDLE, ERROR_INVALID_PARAMETER,
            ERROR_PROCESS_ABORTED, ERROR_SHUTDOWN_IN_PROGRESS, ERROR_TIMEOUT, GENERIC_WRITE,
            HANDLE, INVALID_HANDLE_VALUE, NO_ERROR, WAIT_OBJECT_0, WAIT_TIMEOUT,
        },
        Security::{
            DuplicateTokenEx, SECURITY_ATTRIBUTES, SecurityImpersonation, SetTokenInformation,
            TOKEN_ALL_ACCESS, TOKEN_DUPLICATE, TokenPrimary, TokenSessionId,
        },
        Storage::FileSystem::{CREATE_ALWAYS, CreateFileW, FILE_SHARE_READ},
        System::{
            Console::{
                AttachConsole, CTRL_C_EVENT, GenerateConsoleCtrlEvent, SetConsoleCtrlHandler,
            },
            JobObjects::{
                CreateJobObjectW, JOB_OBJECT_LIMIT_BREAKAWAY_OK,
                JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, JOBOBJECT_EXTENDED_LIMIT_INFORMATION,
                JobObjectExtendedLimitInformation, SetInformationJobObject,
            },
            RemoteDesktop::WTSGetActiveConsoleSessionId,
            Services::*,
            Threading::*,
        },
        UI::WindowsAndMessaging::WTS_CONSOLE_CONNECT,
    },
    w,
};

const SERVICE_NAME: *const u16 = w!("BeamServer");
const NO_CONSOLE_SESSION: u32 = u32::MAX;
const RETRY_AFTER_FAILURE_MS: u32 = 3_000;
const RESTART_DELAY_MS: u32 = 1_000;
const TERMINATION_HELPER_MS: u32 = 3_000;
const GRACEFUL_STOP_MS: u32 = 20_000;

fn win32(ok: i32) -> io::Result<()> {
    if ok == 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

fn handle(raw: HANDLE) -> io::Result<OwnedHandle> {
    if raw.is_null() || raw == INVALID_HANDLE_VALUE {
        return Err(io::Error::last_os_error());
    }
    // Each caller passes a newly created Win32 handle.
    Ok(unsafe { OwnedHandle::from_raw_handle(raw) })
}

fn wide(value: impl AsRef<OsStr>) -> Vec<u16> {
    value.as_ref().encode_wide().chain([0]).collect()
}

fn wait(object: &OwnedHandle, milliseconds: u32) -> io::Result<bool> {
    match unsafe { WaitForSingleObject(object.as_raw_handle(), milliseconds) } {
        WAIT_OBJECT_0 => Ok(true),
        WAIT_TIMEOUT => Ok(false),
        _ => Err(io::Error::last_os_error()),
    }
}

fn termination_pid(pid: &OsStr) -> io::Result<u32> {
    pid.to_str()
        .and_then(|value| value.parse::<u32>().ok())
        .filter(|&value| (1..u32::MAX).contains(&value))
        .ok_or_else(|| io::Error::from_raw_os_error(ERROR_INVALID_PARAMETER as i32))
}

fn interrupt_console(pid: u32) -> io::Result<()> {
    win32(unsafe { AttachConsole(pid) })?;
    // AttachConsole resets the caller's handlers. Ignore our own broadcast.
    win32(unsafe { SetConsoleCtrlHandler(None, 1) })?;
    win32(unsafe { GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0) })
}

pub fn run() -> io::Result<()> {
    let args: Vec<_> = env::args_os().skip(1).collect();
    match args.as_slice() {
        [option, pid] if option == "--terminate" => interrupt_console(termination_pid(pid)?),
        [] => dispatch(),
        _ => Err(io::Error::from_raw_os_error(ERROR_INVALID_PARAMETER as i32)),
    }
}

struct Paths {
    service: PathBuf,
    program: Vec<u16>,
    directory: Vec<u16>,
}

impl Paths {
    fn new() -> io::Result<Self> {
        let service = env::current_exe()?;
        let directory = service
            .parent()
            .and_then(Path::parent)
            .ok_or_else(|| io::Error::from(io::ErrorKind::InvalidInput))?;
        let program = wide(directory.join("beam-server.exe"));
        let directory = wide(directory);
        Ok(Self {
            service,
            program,
            directory,
        })
    }
}

struct Status {
    handle: SERVICE_STATUS_HANDLE,
    current: u32,
}

// The handle is an SCM token shared by the dispatcher and its worker.
// Access, including every SetServiceStatus call, goes through the mutex.
unsafe impl Send for Status {}

impl Status {
    fn report(&mut self, current: u32, exit_code: u32) -> io::Result<()> {
        let status = SERVICE_STATUS {
            dwServiceType: SERVICE_WIN32_OWN_PROCESS,
            dwCurrentState: current,
            dwControlsAccepted: if current == SERVICE_RUNNING {
                SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE
            } else {
                0
            },
            dwWin32ExitCode: exit_code,
            dwCheckPoint: u32::from(current == SERVICE_STOP_PENDING),
            dwWaitHint: if current == SERVICE_STOP_PENDING {
                30_000
            } else {
                0
            },
            ..Default::default()
        };
        win32(unsafe { SetServiceStatus(self.handle, &status) })?;
        self.current = current;
        Ok(())
    }
}

struct Service {
    stop: OwnedHandle,
    session_change: OwnedHandle,
    status: Mutex<Status>,
}

static SERVICE: OnceLock<Service> = OnceLock::new();

fn dispatch() -> io::Result<()> {
    let service = Service {
        stop: handle(unsafe { CreateEventW(null(), 1, 0, null()) })?,
        session_change: handle(unsafe { CreateEventW(null(), 0, 0, null()) })?,
        status: Mutex::new(Status {
            handle: null_mut(),
            current: SERVICE_START_PENDING,
        }),
    };
    SERVICE
        .set(service)
        .map_err(|_| io::Error::other("service dispatcher already initialized"))?;
    let entries = [
        SERVICE_TABLE_ENTRYW {
            lpServiceName: SERVICE_NAME.cast_mut(),
            lpServiceProc: Some(service_main),
        },
        SERVICE_TABLE_ENTRYW::default(),
    ];
    win32(unsafe { StartServiceCtrlDispatcherW(entries.as_ptr()) })
}

unsafe extern "system" fn service_main(_: u32, _: *mut *mut u16) {
    let Some(service) = SERVICE.get() else {
        return;
    };
    let registration =
        unsafe { RegisterServiceCtrlHandlerExW(SERVICE_NAME, Some(service_control), null()) };
    if registration.is_null() {
        // There is no status handle through which to report this failure.
        std::process::exit(io::Error::last_os_error().raw_os_error().unwrap_or(1));
    }

    let result = {
        let mut status = service.status();
        status.handle = registration;
        status.report(SERVICE_START_PENDING, NO_ERROR)
    }
    .and_then(|()| service.supervise());
    let exit_code = match result {
        Ok(()) => NO_ERROR,
        Err(error) => error.raw_os_error().unwrap_or(ERROR_PROCESS_ABORTED as i32) as u32,
    };
    let _ = service.status().report(SERVICE_STOPPED, exit_code);
}

// Windows enforces the machine policy for software SAS from services.
fn request_secure_attention() -> u32 {
    use windows_sys::Win32::{
        Foundation::{FreeLibrary, GetLastError},
        System::LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
    };
    unsafe {
        let module = LoadLibraryExW(
            windows_sys::w!("sas.dll"),
            null_mut(),
            LOAD_LIBRARY_SEARCH_SYSTEM32,
        );
        if module.is_null() {
            return GetLastError();
        }
        let result = if let Some(proc) = GetProcAddress(module, c"SendSAS".as_ptr().cast()) {
            let send = std::mem::transmute::<
                unsafe extern "system" fn() -> isize,
                unsafe extern "system" fn(i32),
            >(proc);
            send(0);
            NO_ERROR
        } else {
            GetLastError()
        };
        FreeLibrary(module);
        result
    }
}

unsafe extern "system" fn service_control(
    control: u32,
    event_type: u32,
    _: *mut c_void,
    _: *mut c_void,
) -> u32 {
    let Some(service) = SERVICE.get() else {
        return ERROR_CALL_NOT_IMPLEMENTED;
    };
    match control {
        128 => return request_secure_attention(),
        SERVICE_CONTROL_INTERROGATE => {}
        SERVICE_CONTROL_SESSIONCHANGE => {
            if event_type == WTS_CONSOLE_CONNECT {
                unsafe { SetEvent(service.session_change.as_raw_handle()) };
            }
        }
        SERVICE_CONTROL_PRESHUTDOWN | SERVICE_CONTROL_STOP => service.request_stop(),
        _ => return ERROR_CALL_NOT_IMPLEMENTED,
    }
    NO_ERROR
}

enum ChildEvent {
    Stop,
    Exited,
    ConsoleChanged,
}

fn wait_for_child(
    stop: &OwnedHandle,
    process: &OwnedHandle,
    change: &OwnedHandle,
) -> io::Result<ChildEvent> {
    // Stop wins if the server exits or a user logs in at the same time.
    let handles = [
        stop.as_raw_handle(),
        process.as_raw_handle(),
        change.as_raw_handle(),
    ];
    match unsafe { WaitForMultipleObjects(handles.len() as u32, handles.as_ptr(), 0, INFINITE) } {
        WAIT_OBJECT_0 => Ok(ChildEvent::Stop),
        1 => Ok(ChildEvent::Exited),
        2 => Ok(ChildEvent::ConsoleChanged),
        _ => Err(io::Error::last_os_error()),
    }
}

impl Service {
    fn status(&self) -> MutexGuard<'_, Status> {
        self.status.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn request_stop(&self) {
        let mut status = self.status();
        if status.current == SERVICE_RUNNING {
            let _ = status.report(SERVICE_STOP_PENDING, NO_ERROR);
        }
        unsafe { SetEvent(self.stop.as_raw_handle()) };
    }

    fn supervise(&self) -> io::Result<()> {
        let paths = Paths::new()?;
        let log = open_log()?;
        self.status().report(SERVICE_RUNNING, NO_ERROR)?;

        let mut delay = 0;
        while !wait(&self.stop, delay)? {
            delay = RETRY_AFTER_FAILURE_MS;
            let session_id = unsafe { WTSGetActiveConsoleSessionId() };
            if session_id == NO_CONSOLE_SESSION {
                continue;
            }
            let Ok(server) = Server::start(session_id, &paths, &log) else {
                continue;
            };
            loop {
                match wait_for_child(&self.stop, &server.process.handle, &self.session_change)? {
                    ChildEvent::ConsoleChanged
                        if unsafe { WTSGetActiveConsoleSessionId() } == session_id =>
                    {
                        continue;
                    }
                    ChildEvent::Stop | ChildEvent::ConsoleChanged => server.stop(&paths),
                    ChildEvent::Exited => {
                        if server.process.exit_code()? == ERROR_SHUTDOWN_IN_PROGRESS {
                            self.request_stop();
                        }
                    }
                }
                break;
            }
            delay = RESTART_DELAY_MS;
        }
        Ok(())
    }
}

fn open_log() -> io::Result<OwnedHandle> {
    let file = wide(env::temp_dir().join("beam-server.log"));
    let attributes = SECURITY_ATTRIBUTES {
        nLength: size_of::<SECURITY_ATTRIBUTES>() as u32,
        bInheritHandle: 1,
        ..Default::default()
    };
    handle(unsafe {
        CreateFileW(
            file.as_ptr(),
            GENERIC_WRITE,
            FILE_SHARE_READ,
            &attributes,
            CREATE_ALWAYS,
            0,
            null_mut(),
        )
    })
}

fn session_token(session_id: u32) -> io::Result<OwnedHandle> {
    let mut token = null_mut();
    win32(unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &mut token) })?;
    let token = handle(token)?;
    let mut duplicate = null_mut();
    win32(unsafe {
        DuplicateTokenEx(
            token.as_raw_handle(),
            TOKEN_ALL_ACCESS,
            null(),
            SecurityImpersonation,
            TokenPrimary,
            &mut duplicate,
        )
    })?;
    let duplicate = handle(duplicate)?;
    win32(unsafe {
        SetTokenInformation(
            duplicate.as_raw_handle(),
            TokenSessionId,
            (&raw const session_id).cast(),
            size_of::<u32>() as u32,
        )
    })?;
    Ok(duplicate)
}

fn child_job() -> io::Result<OwnedHandle> {
    let job = handle(unsafe { CreateJobObjectW(null(), null()) })?;
    let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
    win32(unsafe {
        SetInformationJobObject(
            job.as_raw_handle(),
            JobObjectExtendedLimitInformation,
            (&raw const limits).cast(),
            size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32,
        )
    })?;
    Ok(job)
}

struct Attributes(Vec<usize>);

impl Attributes {
    fn new(count: u32) -> io::Result<Self> {
        let mut bytes = 0;
        unsafe { InitializeProcThreadAttributeList(null_mut(), count, 0, &mut bytes) };
        if bytes == 0 {
            return Err(io::Error::last_os_error());
        }
        // The byte buffer must be suitably aligned for Win32 native fields.
        let mut storage = vec![0usize; bytes.div_ceil(size_of::<usize>())];
        win32(unsafe {
            InitializeProcThreadAttributeList(storage.as_mut_ptr().cast(), count, 0, &mut bytes)
        })?;
        Ok(Self(storage))
    }

    fn as_ptr(&mut self) -> LPPROC_THREAD_ATTRIBUTE_LIST {
        self.0.as_mut_ptr().cast()
    }

    // The value must remain live and stable until the list is deleted.
    unsafe fn add_handle(&mut self, attribute: u32, value: &HANDLE) -> io::Result<()> {
        win32(unsafe {
            UpdateProcThreadAttribute(
                self.as_ptr(),
                0,
                attribute as usize,
                (value as *const HANDLE).cast(),
                size_of::<HANDLE>(),
                null_mut(),
                null(),
            )
        })
    }
}

impl Drop for Attributes {
    fn drop(&mut self) {
        unsafe { DeleteProcThreadAttributeList(self.as_ptr()) };
    }
}

struct Process {
    handle: OwnedHandle,
    id: u32,
}

impl Process {
    // Both handles belong to the caller of a successful process creation.
    unsafe fn from_information(info: PROCESS_INFORMATION) -> Self {
        let _thread = unsafe { OwnedHandle::from_raw_handle(info.hThread) };
        Self {
            handle: unsafe { OwnedHandle::from_raw_handle(info.hProcess) },
            id: info.dwProcessId,
        }
    }

    fn exit_code(&self) -> io::Result<u32> {
        let mut code = 0;
        win32(unsafe { GetExitCodeProcess(self.handle.as_raw_handle(), &mut code) })?;
        Ok(code)
    }

    fn terminate(&self) {
        unsafe { TerminateProcess(self.handle.as_raw_handle(), ERROR_PROCESS_ABORTED) };
    }
}

struct Server {
    process: Process,
    token: OwnedHandle,
    _job: OwnedHandle,
}

impl Server {
    fn start(session_id: u32, paths: &Paths, log: &OwnedHandle) -> io::Result<Self> {
        let token = session_token(session_id)?;
        let job = child_job()?;
        let process = match Self::spawn(&token, paths, &job, Some(log)) {
            Err(error)
                if matches!(
                    error.raw_os_error().map(|code| code as u32),
                    Some(ERROR_INVALID_PARAMETER | ERROR_INVALID_HANDLE)
                ) =>
            {
                // Windows can reject inherited handles between Terminal Services
                // sessions. Beam Server still writes its configured log.
                Self::spawn(&token, paths, &job, None)?
            }
            result => result?,
        };
        Ok(Self {
            process,
            token,
            _job: job,
        })
    }

    fn spawn(
        token: &OwnedHandle,
        paths: &Paths,
        job: &OwnedHandle,
        log: Option<&OwnedHandle>,
    ) -> io::Result<Process> {
        let raw_job = job.as_raw_handle();
        let raw_log = log.map_or(null_mut(), AsRawHandle::as_raw_handle);
        let mut attributes = Attributes::new(1 + u32::from(log.is_some()))?;
        unsafe { attributes.add_handle(PROC_THREAD_ATTRIBUTE_JOB_LIST, &raw_job) }?;
        let mut startup = STARTUPINFOEXW {
            StartupInfo: STARTUPINFOW {
                cb: size_of::<STARTUPINFOEXW>() as u32,
                lpDesktop: w!("winsta0\\default").cast_mut(),
                ..Default::default()
            },
            lpAttributeList: attributes.as_ptr(),
        };
        if log.is_some() {
            unsafe { attributes.add_handle(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &raw_log) }?;
            startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            startup.StartupInfo.hStdOutput = raw_log;
            startup.StartupInfo.hStdError = raw_log;
        }
        let mut info = PROCESS_INFORMATION::default();
        win32(unsafe {
            CreateProcessAsUserW(
                token.as_raw_handle(),
                paths.program.as_ptr(),
                null_mut(),
                null(),
                null(),
                i32::from(log.is_some()),
                CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                null(),
                paths.directory.as_ptr(),
                &startup.StartupInfo,
                &mut info,
            )
        })?;
        Ok(unsafe { Process::from_information(info) })
    }

    fn notify(&self, paths: &Paths) -> io::Result<()> {
        let program = wide(&paths.service);
        let mut command = OsStr::new("\"")
            .encode_wide()
            .chain(paths.service.as_os_str().encode_wide())
            .chain(format!("\" --terminate {}", self.process.id).encode_utf16())
            .chain([0])
            .collect::<Vec<_>>();
        let startup = STARTUPINFOW {
            cb: size_of::<STARTUPINFOW>() as u32,
            lpDesktop: w!("winsta0\\default").cast_mut(),
            ..Default::default()
        };
        let mut info = PROCESS_INFORMATION::default();
        win32(unsafe {
            CreateProcessAsUserW(
                self.token.as_raw_handle(),
                program.as_ptr(),
                command.as_mut_ptr(),
                null(),
                null(),
                0,
                CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS,
                null(),
                paths.directory.as_ptr(),
                &startup,
                &mut info,
            )
        })?;
        let helper = unsafe { Process::from_information(info) };
        if !wait(&helper.handle, TERMINATION_HELPER_MS)? {
            helper.terminate();
            return Err(io::Error::from_raw_os_error(ERROR_TIMEOUT as i32));
        }
        match helper.exit_code()? {
            NO_ERROR => Ok(()),
            code => Err(io::Error::from_raw_os_error(code as i32)),
        }
    }

    fn stop(&self, paths: &Paths) {
        if self.notify(paths).is_ok()
            && matches!(wait(&self.process.handle, GRACEFUL_STOP_MS), Ok(true))
        {
            return;
        }
        self.process.terminate();
        let _ = wait(&self.process.handle, RESTART_DELAY_MS);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_special_console_ids_and_non_numeric_arguments() {
        for value in ["", "-1", "0", "4294967295", "4294967296", "55x"] {
            assert!(termination_pid(OsStr::new(value)).is_err(), "{value}");
        }
        assert_eq!(termination_pid(OsStr::new("55")).unwrap(), 55);
    }

    #[test]
    fn stop_has_priority_over_process_exit_and_session_change() {
        let stop = handle(unsafe { CreateEventW(null(), 1, 0, null()) }).unwrap();
        let process = handle(unsafe { CreateEventW(null(), 1, 0, null()) }).unwrap();
        let change = handle(unsafe { CreateEventW(null(), 0, 1, null()) }).unwrap();
        assert!(matches!(
            wait_for_child(&stop, &process, &change),
            Ok(ChildEvent::ConsoleChanged)
        ));
        assert!(!wait(&change, 0).unwrap());
        win32(unsafe { SetEvent(process.as_raw_handle()) }).unwrap();
        assert!(matches!(
            wait_for_child(&stop, &process, &change),
            Ok(ChildEvent::Exited)
        ));
        win32(unsafe { SetEvent(stop.as_raw_handle()) }).unwrap();
        win32(unsafe { SetEvent(change.as_raw_handle()) }).unwrap();
        assert!(matches!(
            wait_for_child(&stop, &process, &change),
            Ok(ChildEvent::Stop)
        ));
    }

    #[test]
    fn a_child_created_with_the_job_attribute_dies_when_the_job_closes() -> io::Result<()> {
        use windows_sys::Win32::System::SystemInformation::GetSystemDirectoryW;

        let mut directory = [0; 260];
        let length = unsafe { GetSystemDirectoryW(directory.as_mut_ptr(), directory.len() as u32) };
        assert!(length > 0 && (length as usize) < directory.len());
        let program: Vec<_> = directory[..length as usize]
            .iter()
            .copied()
            .chain("\\ping.exe".encode_utf16())
            .chain([0])
            .collect();
        let mut command = wide("ping.exe -n 40 127.0.0.1");
        let job = child_job()?;
        let raw_job = job.as_raw_handle();
        let mut attributes = Attributes::new(1)?;
        unsafe { attributes.add_handle(PROC_THREAD_ATTRIBUTE_JOB_LIST, &raw_job) }?;
        let startup = STARTUPINFOEXW {
            StartupInfo: STARTUPINFOW {
                cb: size_of::<STARTUPINFOEXW>() as u32,
                ..Default::default()
            },
            lpAttributeList: attributes.as_ptr(),
        };
        let mut info = PROCESS_INFORMATION::default();
        win32(unsafe {
            CreateProcessW(
                program.as_ptr(),
                command.as_mut_ptr(),
                null(),
                null(),
                0,
                CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                null(),
                null(),
                &startup.StartupInfo,
                &mut info,
            )
        })?;
        let process = unsafe { Process::from_information(info) };
        assert!(!wait(&process.handle, 0)?);
        drop(attributes);
        drop(job);
        assert!(wait(&process.handle, 3_000)?);
        Ok(())
    }
}
