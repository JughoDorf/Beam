use std::{
    fs::File,
    io::{self, Error, ErrorKind, Read, Write},
    path::Path,
};

use ring::rand::{SecureRandom, SystemRandom};

use crate::{server_info::Text, state_file};
#[path = "../../wire/beam_id.rs"]
mod wire_id;

use wire_id::{DIGITS, Identity};

type Id = [u8; DIGITS];
const FILE: &str = "reserved-id";

fn random() -> io::Result<Id> {
    let rng = SystemRandom::new();
    loop {
        let mut bytes = [0; 4];
        rng.fill(&mut bytes)
            .map_err(|_| Error::other("Beam ID random source unavailable"))?;
        let value = u32::from_ne_bytes(bytes);
        // Four complete copies of the nine-digit range avoid modulo bias.
        if value < 3_600_000_000 {
            let digits = (100_000_000 + value % 900_000_000).to_string();
            return Ok(wire_id::canonical(digits.as_bytes()).expect("generated nine-digit ID"));
        }
    }
}

fn read(path: &Path) -> io::Result<Option<Id>> {
    let file = match File::open(path) {
        Ok(file) => file,
        Err(error) if error.kind() == ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    let mut digits = Vec::with_capacity(DIGITS + 1);
    file.take((DIGITS + 1) as u64).read_to_end(&mut digits)?;
    wire_id::canonical(&digits)
        .map(Some)
        .ok_or_else(|| Error::new(ErrorKind::InvalidData, "Invalid reserved Beam ID"))
}

fn reserve(directory: &Path) -> io::Result<Id> {
    let path = directory.join(FILE);
    if let Some(id) = read(&path)? {
        return Ok(id);
    }
    let generated = random()?;
    // The directory's access control is set by the Windows integration
    // before staging here. Move the complete file without replacing a winner.
    match state_file::publish(
        &path,
        |file| file.write_all(&generated),
        |source| install(source, &path),
    ) {
        Ok(()) => Ok(generated),
        Err(error) => match read(&path)? {
            Some(id) => Ok(id),
            None => Err(error),
        },
    }
}

#[cfg(windows)]
fn install(source: &Path, target: &Path) -> io::Result<()> {
    use std::{iter::once, os::windows::ffi::OsStrExt};
    use windows_sys::Win32::Storage::FileSystem::{MOVEFILE_WRITE_THROUGH, MoveFileExW};

    let wide = |path: &Path| {
        path.as_os_str()
            .encode_wide()
            .chain(once(0))
            .collect::<Vec<_>>()
    };
    let source = wide(source);
    let target = wide(target);
    if unsafe { MoveFileExW(source.as_ptr(), target.as_ptr(), MOVEFILE_WRITE_THROUGH) } == 0 {
        return Err(Error::last_os_error());
    }
    Ok(())
}

#[cfg(not(windows))]
fn install(source: &Path, target: &Path) -> io::Result<()> {
    // Unit tests can exercise exclusive publication on other platforms.
    std::fs::hard_link(source, target)?;
    let _ = std::fs::remove_file(source);
    Ok(())
}

#[repr(i32)]
enum ReadStatus {
    Invalid = -2,
    Failed = -1,
    Missing = 0,
    Present = 1,
}

// All string input is borrowed UTF-8. Output receives the same raw nine bytes
// used by existing reserved-id files, with no trailing newline.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_connect_reserved_id(
    directory: Text,
    create: bool,
    output: &mut Id,
) -> ReadStatus {
    if directory.is_missing() {
        return ReadStatus::Failed;
    }
    let Ok(directory) = (unsafe { directory.read() }) else {
        return ReadStatus::Failed;
    };
    if directory.is_empty() {
        return ReadStatus::Failed;
    }
    let directory = Path::new(directory);
    let result = if create {
        reserve(directory).map(Some)
    } else {
        read(&directory.join(FILE))
    };
    match result {
        Ok(Some(id)) => {
            *output = id;
            ReadStatus::Present
        }
        Ok(None) => ReadStatus::Missing,
        Err(error) if error.kind() == ErrorKind::InvalidData => ReadStatus::Invalid,
        Err(_) => ReadStatus::Failed,
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_connect_random_id(output: &mut Id) -> bool {
    match random() {
        Ok(id) => {
            *output = id;
            true
        }
        Err(_) => false,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_connect_derive_id(id: Text, output: &mut Identity) -> bool {
    if id.is_missing() {
        return false;
    }
    let Some(id) = wire_id::canonical(unsafe { id.bytes() }) else {
        return false;
    };
    *output = wire_id::derive(&id);
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{fs, sync::Barrier};

    #[test]
    fn existing_reserved_id_is_preserved_and_corrupt_state_is_not_replaced() -> io::Result<()> {
        let directory =
            std::env::temp_dir().join(format!("beam-id-{}", crate::accounts::random_hex::<12>()?));
        fs::create_dir(&directory)?;
        let path = directory.join(FILE);
        let result = (|| {
            fs::write(&path, b"482913557")?;
            assert_eq!(reserve(&directory)?, *b"482913557");
            fs::write(&path, b"482913557\n")?;
            assert_eq!(
                reserve(&directory).unwrap_err().kind(),
                ErrorKind::InvalidData
            );
            assert_eq!(fs::read(&path)?, b"482913557\n");
            Ok(())
        })();
        let _ = fs::remove_file(path);
        let _ = fs::remove_dir(directory);
        result
    }

    #[test]
    fn competing_writers_return_the_complete_id_that_was_published_first() -> io::Result<()> {
        let directory =
            std::env::temp_dir().join(format!("beam-id-{}", crate::accounts::random_hex::<12>()?));
        fs::create_dir(&directory)?;
        let barrier = Barrier::new(8);
        let result = (|| {
            let ids = std::thread::scope(|scope| {
                let futures: Vec<_> = (0..8)
                    .map(|_| {
                        scope.spawn(|| {
                            barrier.wait();
                            reserve(&directory)
                        })
                    })
                    .collect();
                futures
                    .into_iter()
                    .map(|future| future.join().unwrap())
                    .collect::<io::Result<Vec<_>>>()
            })?;
            let path = directory.join(FILE);
            let id = read(&path)?.expect("published ID");
            assert!(ids.iter().all(|value| *value == id));
            assert_eq!(fs::read_dir(&directory)?.count(), 1);
            Ok(())
        })();
        let _ = fs::remove_file(directory.join(FILE));
        let _ = fs::remove_dir(directory);
        result
    }
}
