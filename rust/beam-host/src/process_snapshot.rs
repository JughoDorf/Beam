use std::{ffi::c_void, slice, sync::OnceLock};

use windows::Win32::{
    Foundation::{NTSTATUS, STATUS_INFO_LENGTH_MISMATCH},
    System::{RemoteDesktop::ProcessIdToSessionId, WindowsProgramming::SYSTEM_PROCESS_INFORMATION},
};
use windows_sys::Win32::System::{
    LibraryLoader::{GetModuleHandleW, GetProcAddress},
    Threading::GetCurrentProcessId,
};

const SYSTEM_PROCESS_INFORMATION_CLASS: i32 = 5;
const INITIAL_BYTES: usize = 512 * 1024;
const MAX_BYTES: usize = 32 * 1024 * 1024;
type Query = unsafe extern "system" fn(i32, *mut c_void, u32, *mut u32) -> NTSTATUS;

#[derive(Debug)]
pub(super) struct Process {
    pub id: u32,
    pub parent: u32,
    pub created: u64,
    pub executable: String,
}

#[derive(Default)]
pub(super) struct Reader {
    buffer: Vec<u64>,
}

fn query() -> Option<Query> {
    static QUERY: OnceLock<Option<Query>> = OnceLock::new();
    *QUERY.get_or_init(|| unsafe {
        let module = GetModuleHandleW(windows::core::w!("ntdll.dll").as_ptr());
        if module.is_null() {
            return None;
        }
        GetProcAddress(module, c"NtQuerySystemInformation".as_ptr().cast()).map(|function| {
            std::mem::transmute::<unsafe extern "system" fn() -> isize, Query>(function)
        })
    })
}

impl Reader {
    pub(super) fn read(&mut self) -> Option<Vec<Process>> {
        let query = query()?;
        let mut session = 0;
        unsafe { ProcessIdToSessionId(GetCurrentProcessId(), &mut session).ok()? };
        if self.buffer.is_empty() {
            self.buffer.resize(INITIAL_BYTES / size_of::<u64>(), 0);
        }
        for _ in 0..5 {
            let capacity = self.buffer.len() * size_of::<u64>();
            let mut written = 0;
            let status = unsafe {
                query(
                    SYSTEM_PROCESS_INFORMATION_CLASS,
                    self.buffer.as_mut_ptr().cast(),
                    capacity as u32,
                    &mut written,
                )
            };
            if status.is_ok() && written as usize <= capacity {
                let data = unsafe {
                    slice::from_raw_parts(self.buffer.as_ptr().cast::<u8>(), written as usize)
                };
                return parse(data, session);
            }
            if status != STATUS_INFO_LENGTH_MISMATCH {
                break;
            }
            let target = (written as usize + 64 * 1024).max(capacity * 2);
            if target > MAX_BYTES {
                break;
            }
            self.buffer.resize(target.div_ceil(size_of::<u64>()), 0);
        }
        None
    }
}

fn parse(data: &[u8], session: u32) -> Option<Vec<Process>> {
    let mut processes = Vec::with_capacity(256);
    let mut offset = 0;
    loop {
        let header_end = offset + size_of::<SYSTEM_PROCESS_INFORMATION>();
        let header = data.get(offset..header_end)?;
        let row = unsafe {
            header
                .as_ptr()
                .cast::<SYSTEM_PROCESS_INFORMATION>()
                .read_unaligned()
        };
        if row.SessionId == session && !row.UniqueProcessId.0.is_null() {
            // Same fields as the legacy reader. Windows exposes these two offsets
            // as reserved in the public header. The live fixture compares their
            // values against GetProcessTimes and Toolhelp on the running OS.
            let created = u64::from_le_bytes(row.Reserved1[24..32].try_into().ok()?);
            let name = row.ImageName;
            let executable = if name.Length == 0 {
                String::new()
            } else {
                let start = name.Buffer.0.addr().checked_sub(data.as_ptr().addr())?;
                let end = start.checked_add(usize::from(name.Length))?;
                let bytes = data.get(start..end)?;
                if bytes.len() % 2 != 0 || !bytes.as_ptr().cast::<u16>().is_aligned() {
                    return None;
                }
                let units =
                    unsafe { slice::from_raw_parts(bytes.as_ptr().cast::<u16>(), bytes.len() / 2) };
                String::from_utf16_lossy(units)
            };
            processes.push(Process {
                id: u32::try_from(row.UniqueProcessId.0.addr()).ok()?,
                parent: u32::try_from(row.Reserved2.addr()).ok()?,
                created,
                executable,
            });
        }
        if row.NextEntryOffset == 0 {
            return Some(processes);
        }
        let next = row.NextEntryOffset as usize;
        if next < size_of::<SYSTEM_PROCESS_INFORMATION>() {
            return None;
        }
        offset = offset.checked_add(next)?;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use windows_sys::Win32::{
        Foundation::FILETIME,
        System::Threading::{GetCurrentProcess, GetProcessTimes},
    };

    #[test]
    fn snapshot_agrees_with_windows_about_the_running_test() {
        let processes = Reader::default().read().expect("process snapshot");
        let me = processes
            .iter()
            .find(|p| p.id == std::process::id())
            .unwrap();
        let (mut created, mut exited, mut kernel, mut user) = (
            FILETIME::default(),
            FILETIME::default(),
            FILETIME::default(),
            FILETIME::default(),
        );
        assert_ne!(
            unsafe {
                GetProcessTimes(
                    GetCurrentProcess(),
                    &mut created,
                    &mut exited,
                    &mut kernel,
                    &mut user,
                )
            },
            0
        );
        let exe = std::env::current_exe().unwrap();
        assert_eq!(me.executable, exe.file_name().unwrap().to_string_lossy());
        assert_eq!(
            me.created,
            u64::from(created.dwHighDateTime) << 32 | u64::from(created.dwLowDateTime)
        );
    }
}
