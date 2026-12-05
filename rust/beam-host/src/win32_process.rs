use std::{
    env,
    ffi::{OsString, c_void},
    os::windows::ffi::{OsStrExt, OsStringExt},
    path::{Path, PathBuf},
    ptr::{null, null_mut},
    slice,
};

use windows_sys::{
    Win32::{
        Foundation::{ERROR_FILE_NOT_FOUND, GetLastError, HANDLE},
        Storage::FileSystem::{
            FILE_ATTRIBUTE_DIRECTORY, GetFileAttributesW, INVALID_FILE_ATTRIBUTES, SearchPathW,
        },
        System::{
            Environment::NeedCurrentDirectoryForExePathW,
            SystemInformation::{GetSystemDirectoryW, GetWindowsDirectoryW},
            Threading::{CreateProcessAsUserW, CreateProcessW, PROCESS_INFORMATION, STARTUPINFOW},
        },
    },
    w,
};

#[derive(Clone, Copy)]
#[repr(C)]
struct Wide {
    data: *const u16,
    len: usize,
}

impl Wide {
    // The FFI caller keeps the backing string valid through the call.
    unsafe fn units(&self) -> &[u16] {
        if self.len == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(self.data, self.len) }
        }
    }
}

fn space(value: u16) -> bool {
    value == u16::from(b' ') || value == u16::from(b'\t')
}

fn quote(value: u16) -> bool {
    value == u16::from(b'"')
}

fn qualified(name: &[u16]) -> bool {
    name.iter()
        .any(|&value| matches!(value, 0x2f | 0x3a | 0x5c))
}

fn z(units: &[u16]) -> Vec<u16> {
    units.iter().copied().chain([0]).collect()
}

fn directory(get: unsafe extern "system" fn(*mut u16, u32) -> u32) -> Option<PathBuf> {
    let mut buffer = [0; 260];
    let length = unsafe { get(buffer.as_mut_ptr(), buffer.len() as u32) } as usize;
    (length != 0 && length < buffer.len()).then(|| OsString::from_wide(&buffer[..length]).into())
}

fn append_directory(search: &mut Vec<u16>, directory: &Path) {
    if directory.as_os_str().is_empty() {
        return;
    }
    if !search.is_empty() {
        search.push(b';'.into());
    }
    search.extend(directory.as_os_str().encode_wide());
}

fn search_path(
    name: &[u16],
    working_dir: &[u16],
    configured: Option<&[u16]>,
    executable: bool,
) -> Vec<u16> {
    let mut search = Vec::new();
    let work = PathBuf::from(OsString::from_wide(working_dir));
    if !executable {
        append_directory(&mut search, &work);
    }
    if let Some(parent) = env::current_exe().ok().as_deref().and_then(Path::parent) {
        append_directory(&mut search, parent);
    }
    if (!executable || unsafe { NeedCurrentDirectoryForExePathW(name.as_ptr()) != 0 })
        && let Ok(current) = env::current_dir()
    {
        append_directory(&mut search, &current);
    }
    if let Some(system) = directory(GetSystemDirectoryW) {
        append_directory(&mut search, &system);
    }
    if let Some(windows) = directory(GetWindowsDirectoryW) {
        append_directory(&mut search, &windows.join("System"));
        append_directory(&mut search, &windows);
    }
    if executable {
        append_directory(&mut search, &work);
    }
    if let Some(configured) = configured {
        append_directory(&mut search, Path::new(&OsString::from_wide(configured)));
    } else if let Some(inherited) = env::var_os("PATH") {
        append_directory(&mut search, Path::new(&inherited));
    }
    search.push(0);
    search
}

// SearchPathW receives an explicit search list. Neither this lookup nor
// CreateProcess changes the parent's current directory or environment.
fn find(name: &[u16], search: &[u16], extension: *const u16) -> Option<Vec<u16>> {
    let mut path = vec![0; 260];
    loop {
        let length = unsafe {
            SearchPathW(
                search.as_ptr(),
                name.as_ptr(),
                extension,
                path.len() as u32,
                path.as_mut_ptr(),
                null_mut(),
            )
        } as usize;
        if length == 0 || length > 32_767 {
            return None;
        }
        if length >= path.len() {
            path.resize(length + 1, 0);
            continue;
        }
        let attributes = unsafe { GetFileAttributesW(path.as_ptr()) };
        if attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_DIRECTORY != 0 {
            return None;
        }
        path.truncate(length + 1);
        return Some(path);
    }
}

fn find_executable(
    command: &[u16],
    working_dir: &[u16],
    configured: Option<&[u16]>,
) -> Result<Option<Vec<u16>>, u32> {
    let first = command
        .iter()
        .position(|&value| !space(value))
        .unwrap_or(command.len());
    let command = &command[first..];
    let Some(&first) = command.first() else {
        return Ok(None);
    };
    let (quoted, first) = if quote(first) {
        let Some(end) = command[1..].iter().position(|&value| quote(value)) else {
            return Ok(None);
        };
        (true, &command[1..end + 1])
    } else {
        let end = command
            .iter()
            .position(|&value| space(value))
            .unwrap_or(command.len());
        (false, &command[..end])
    };
    if first.is_empty() || qualified(first) {
        return Ok(None);
    }
    let name = z(first);
    let search = search_path(&name, working_dir, configured, true);
    if let Some(application) = find(&name, &search, w!(".exe")) {
        return Ok(Some(application));
    }
    if !quoted {
        // Windows also accepts an unquoted executable name with spaces.
        // Leave directory-qualified prefixes to the platform's parser.
        for end in (first.len() + 1..=command.len()).filter(|&end| {
            command.get(end).is_none_or(|&value| space(value))
                && command.get(end - 1).is_some_and(|&value| !space(value))
        }) {
            let prefix = &command[..end];
            if qualified(prefix) {
                break;
            }
            if let Some(application) = find(&z(prefix), &search, w!(".exe")) {
                return Ok(Some(application));
            }
        }
    }
    Err(ERROR_FILE_NOT_FOUND)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_find_launch_file(
    name: Wide,
    working_dir: Wide,
    configured: Wide,
    output: *mut u16,
    capacity: usize,
) -> usize {
    let (name, work, path) = unsafe {
        (
            name.units(),
            working_dir.units(),
            (!configured.data.is_null()).then(|| configured.units()),
        )
    };
    if name.is_empty() || qualified(name) {
        return 0;
    }
    let name = z(name);
    let search = search_path(&name, work, path, false);
    let Some(found) = find(&name, &search, null()) else {
        return 0;
    };
    if found.len() > capacity {
        return 0;
    }
    unsafe { output.copy_from_nonoverlapping(found.as_ptr(), found.len()) };
    found.len() - 1
}

#[repr(C)]
struct Launch {
    token: HANDLE,
    command: *mut u16,
    command_len: usize,
    directory: Wide,
    search_path: Wide,
    environment: *const c_void,
    startup: *const STARTUPINFOW,
    flags: u32,
    inherit_handles: bool,
}

/// The native caller owns the buffers, token and startup attributes. On
/// success the process and thread handles are transferred to the caller.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_start_process(
    request: &Launch,
    result: *mut PROCESS_INFORMATION,
) -> u32 {
    let command = unsafe { slice::from_raw_parts(request.command, request.command_len) };
    let directory = unsafe { request.directory.units() };
    let configured =
        (!request.search_path.data.is_null()).then(|| unsafe { request.search_path.units() });
    let application = match find_executable(command, directory, configured) {
        Ok(application) => application,
        Err(code) => return code,
    };
    let name = application.as_ref().map_or_else(null, |path| path.as_ptr());
    let directory = if directory.is_empty() {
        null()
    } else {
        request.directory.data
    };
    let inherit = i32::from(request.inherit_handles);
    let started = unsafe {
        if request.token.is_null() {
            CreateProcessW(
                name,
                request.command,
                null(),
                null(),
                inherit,
                request.flags,
                request.environment,
                directory,
                request.startup,
                result,
            )
        } else {
            CreateProcessAsUserW(
                request.token,
                name,
                request.command,
                null(),
                null(),
                inherit,
                request.flags,
                request.environment,
                directory,
                request.startup,
                result,
            )
        }
    };
    if started == 0 {
        unsafe { GetLastError() }
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use std::{
        fs,
        mem::size_of,
        os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle},
    };
    use windows_sys::Win32::{
        Foundation::WAIT_OBJECT_0,
        System::Threading::{CREATE_NO_WINDOW, GetExitCodeProcess, WaitForSingleObject},
    };

    use super::*;

    fn view(text: &[u16]) -> Wide {
        Wide {
            data: text.as_ptr(),
            len: text.len(),
        }
    }

    #[test]
    fn private_path_resolves_quoted_program_and_preserves_a_fast_exit() -> std::io::Result<()> {
        let inherited_path = env::var_os("PATH");
        let root = env::temp_dir().join(format!(
            "beam-launch-{}",
            crate::accounts::random_hex::<12>()?
        ));
        let configured = root.join("private binaries");
        fs::create_dir_all(&configured)?;
        let result = (|| {
            let system = directory(GetSystemDirectoryW).expect("Windows system directory");
            let program = configured.join("Beam launch fixture.exe");
            fs::copy(system.join("cmd.exe"), &program)?;
            let search: Vec<_> = configured.as_os_str().encode_wide().collect();
            let mut command: Vec<_> = "\"Beam launch fixture\" /d /c exit 37"
                .encode_utf16()
                .chain([0])
                .collect();
            let work: Vec<_> = root.as_os_str().encode_wide().chain([0]).collect();
            let startup = STARTUPINFOW {
                cb: size_of::<STARTUPINFOW>() as u32,
                ..Default::default()
            };
            let request = Launch {
                token: null_mut(),
                command: command.as_mut_ptr(),
                command_len: command.len() - 1,
                directory: view(&work[..work.len() - 1]),
                search_path: view(&search),
                environment: null(),
                startup: &startup,
                flags: CREATE_NO_WINDOW,
                inherit_handles: false,
            };
            let mut process = PROCESS_INFORMATION::default();
            let status = unsafe { beam_win32_start_process(&request, &mut process) };
            assert_eq!(status, 0);
            let child = unsafe { OwnedHandle::from_raw_handle(process.hProcess) };
            let _thread = unsafe { OwnedHandle::from_raw_handle(process.hThread) };
            assert_eq!(
                unsafe { WaitForSingleObject(child.as_raw_handle(), 5000) },
                WAIT_OBJECT_0
            );
            let mut exit = 0;
            assert_ne!(
                unsafe { GetExitCodeProcess(child.as_raw_handle(), &mut exit) },
                0
            );
            assert_eq!(exit, 37);
            assert_eq!(env::var_os("PATH"), inherited_path);
            Ok(())
        })();
        let _ = fs::remove_file(configured.join("Beam launch fixture.exe"));
        let _ = fs::remove_dir(&configured);
        let _ = fs::remove_dir(&root);
        result
    }
}
