use std::{
    fs::{self, File, OpenOptions},
    io,
    os::windows::fs::{MetadataExt, OpenOptionsExt},
    path::Path,
};
use windows_sys::Win32::{
    Foundation::{CloseHandle, ERROR_INVALID_PARAMETER, GetLastError, WAIT_OBJECT_0},
    Storage::FileSystem::{FILE_ATTRIBUTE_REPARSE_POINT, FILE_SHARE_READ},
    System::Threading::{OpenProcess, PROCESS_SYNCHRONIZE, WaitForSingleObject},
};

fn owner(path: &Path) -> Option<u32> {
    let name = path.file_name()?.to_str()?;
    let (pid, stamp) = name
        .strip_prefix("session-")?
        .strip_suffix(".beamprofile")?
        .split_once('-')?;
    if !pid.bytes().all(|b| b.is_ascii_digit())
        || stamp.is_empty()
        || !stamp.bytes().all(|b| b.is_ascii_digit())
    {
        return None;
    }
    pid.parse().ok().filter(|pid| *pid != 0)
}

fn exited(pid: u32) -> bool {
    unsafe {
        let handle = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if handle.is_null() {
            // Access denied or any ambiguous result must preserve the file.
            return GetLastError() == ERROR_INVALID_PARAMETER;
        }
        let stopped = WaitForSingleObject(handle, 0) == WAIT_OBJECT_0;
        CloseHandle(handle);
        stopped
    }
}

fn cleanup(directory: &Path) -> io::Result<()> {
    let metadata = match fs::symlink_metadata(directory) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(()),
        result => result?,
    };
    if !metadata.is_dir() || metadata.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0 {
        return Ok(());
    }
    for entry in fs::read_dir(directory)?.flatten() {
        let path = entry.path();
        if entry.file_type().is_ok_and(|ty| ty.is_file()) && owner(&path).is_some_and(exited) {
            // Another launcher can clean the same entry, or a child viewer can
            // still hold it without FILE_SHARE_DELETE after losing its parent.
            let _ = fs::remove_file(path);
        }
    }
    Ok(())
}

pub(super) fn on_start() -> Option<File> {
    let directory = crate::launcher::client_directory().ok()?.join("Active");
    let mut args = std::env::args_os().skip(1);
    let lease = args
        .find(|arg| arg == "--profile")
        .and_then(|_| args.next())
        .and_then(|arg| {
            let path = Path::new(&arg);
            if path.parent() != Some(directory.as_path()) || owner(path).is_none() {
                return None;
            }
            OpenOptions::new()
                .read(true)
                .share_mode(FILE_SHARE_READ)
                .open(path)
                .ok()
        });
    if let Err(err) = cleanup(&directory) {
        eprintln!("Beam: could not inspect temporary session profiles: {err}");
    }
    lease
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        process::{Command, Stdio},
        time::{SystemTime, UNIX_EPOCH},
    };

    #[test]
    fn removes_only_orphan_snapshots_and_preserves_a_parallel_viewer() -> io::Result<()> {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let directory =
            std::env::temp_dir().join(format!("beam-profile-test-{}-{stamp}", std::process::id()));
        fs::create_dir(&directory)?;
        let mut child = Command::new("cmd.exe")
            .args(["/d", "/q"])
            .stdin(Stdio::piped())
            .stdout(Stdio::null())
            .spawn()?;
        let snapshot = directory.join(format!("session-{}-{stamp}.beamprofile", child.id()));
        let other = directory.join("not-a-session.beamprofile");
        fs::write(&snapshot, [])?;
        fs::write(&other, [])?;
        cleanup(&directory)?;
        assert!(snapshot.is_file() && other.is_file());
        let viewer = OpenOptions::new()
            .read(true)
            .share_mode(FILE_SHARE_READ)
            .open(&snapshot)?;
        drop(child.stdin.take());
        child.wait()?;
        cleanup(&directory)?;
        assert!(snapshot.is_file());
        drop(viewer);
        cleanup(&directory)?;
        assert!(!snapshot.exists() && other.is_file());
        fs::remove_file(other)?;
        fs::remove_dir(directory)
    }
}
