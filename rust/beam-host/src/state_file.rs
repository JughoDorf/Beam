use std::{
    ffi::c_void,
    fs::{self, File, OpenOptions},
    io::{self, BufReader, Error, ErrorKind, Write},
    path::Path,
    slice, str,
    sync::Mutex,
};

use serde::Serialize;
use serde_json::{Map, Value};

static STATE_UPDATE: Mutex<()> = Mutex::new(());

pub(crate) fn persist(path: &Path, data: &impl Serialize) -> io::Result<()> {
    replace(path, |file| {
        serde_json::to_writer_pretty(&mut *file, data)?;
        file.write_all(b"\n")
    })
}

pub(crate) fn replace(
    path: &Path,
    write: impl FnOnce(&mut File) -> io::Result<()>,
) -> io::Result<()> {
    publish(path, write, |temporary| fs::rename(temporary, path))
}

pub(crate) fn publish(
    path: &Path,
    write: impl FnOnce(&mut File) -> io::Result<()>,
    install: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<()> {
    let directory = path
        .parent()
        .filter(|parent| !parent.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    fs::create_dir_all(directory)?;
    let temporary = directory.join(format!(
        ".beam-state-{}.tmp",
        crate::accounts::random_hex::<16>()?
    ));
    let mut file = OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(&temporary)?;
    let result = write(&mut file).and_then(|()| file.sync_all());
    drop(file);
    let result = result.and_then(|()| install(&temporary));
    if result.is_err() {
        let _ = fs::remove_file(&temporary);
    }
    result
}

fn update(path: &Path, fields: Map<String, Value>) -> io::Result<()> {
    let _lock = STATE_UPDATE
        .lock()
        .map_err(|_| Error::other("Beam state lock failed"))?;
    let mut existing = read(path)?.unwrap_or_default();
    existing.extend(fields);
    persist(path, &existing)
}

fn read(path: &Path) -> io::Result<Option<Map<String, Value>>> {
    match File::open(path) {
        Ok(file) => Ok(Some(serde_json::from_reader(BufReader::new(file))?)),
        Err(error) if error.kind() == ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error),
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_state_read_pairings(
    path: *const u8,
    path_len: usize,
    context: *mut c_void,
    copy: extern "C" fn(*mut c_void, *const u8, usize) -> bool,
) -> i32 {
    if path.is_null() || !(1..=131072).contains(&path_len) {
        return -1;
    }
    let Ok(path) = str::from_utf8(unsafe { slice::from_raw_parts(path, path_len) }) else {
        return -1;
    };
    match read(Path::new(path)) {
        Ok(Some(mut fields)) => {
            let pairings = fields.remove("root").unwrap_or(Value::Null);
            match serde_json::to_vec(&pairings) {
                Ok(bytes) if copy(context, bytes.as_ptr(), bytes.len()) => 1,
                _ => -1,
            }
        }
        Ok(None) => 0,
        Err(_) => -1,
    }
}

// Inputs are borrowed UTF-8 buffers. This function never exposes credentials
// or certificates in diagnostics and returns false on any failed write.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_state_update(
    path: *const u8,
    path_len: usize,
    fields: *const u8,
    len: usize,
) -> bool {
    if path.is_null()
        || fields.is_null()
        || !(1..=131072).contains(&path_len)
        || !(1..=isize::MAX as usize).contains(&len)
    {
        return false;
    }
    let Ok(path) = str::from_utf8(unsafe { slice::from_raw_parts(path, path_len) }) else {
        return false;
    };
    let Ok(fields) = serde_json::from_slice(unsafe { slice::from_raw_parts(fields, len) }) else {
        return false;
    };
    update(Path::new(path), fields).is_ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn interrupted_write_keeps_the_previous_file_and_discards_the_temporary_one() -> io::Result<()>
    {
        let directory = std::env::temp_dir().join(format!(
            "beam-state-write-test-{}",
            crate::accounts::random_hex::<16>()?
        ));
        fs::create_dir(&directory)?;
        let path = directory.join("snapshot");
        let result = (|| {
            fs::write(&path, b"complete previous snapshot")?;
            let failed = replace(&path, |file| {
                file.write_all(b"partial new snapshot")?;
                Err(Error::other("interrupted write"))
            });
            assert!(failed.is_err());
            assert_eq!(fs::read(&path)?, b"complete previous snapshot");
            assert_eq!(fs::read_dir(&directory)?.count(), 1);
            Ok(())
        })();
        let _ = fs::remove_file(path);
        let _ = fs::remove_dir(directory);
        result
    }

    #[test]
    fn concurrent_updates_preserve_other_fields_and_invalid_state() -> io::Result<()> {
        let path = std::env::temp_dir().join(format!(
            "beam-state-test-{}.json",
            crate::accounts::random_hex::<16>()?
        ));
        let result = (|| {
            persist(
                &path,
                &json!({"external": ["kept"], "root": {"uniqueid": "old"}}),
            )?;
            std::thread::scope(|scope| {
                let devices = scope.spawn(|| {
                    update(
                        &path,
                        Map::from_iter([(
                            "root".into(),
                            json!({"uniqueid": "new", "named_devices": []}),
                        )]),
                    )
                });
                let credentials = scope.spawn(|| {
                    update(
                        &path,
                        Map::from_iter([
                            ("username".into(), json!("test")),
                            ("salt".into(), json!("salt")),
                            ("password".into(), json!("hash")),
                        ]),
                    )
                });
                devices.join().unwrap()?;
                credentials.join().unwrap()
            })?;
            let saved: Value = serde_json::from_slice(&fs::read(&path)?)?;
            assert_eq!(saved["external"], json!(["kept"]));
            assert_eq!(
                saved["root"],
                json!({"uniqueid": "new", "named_devices": []})
            );
            assert_eq!(saved["username"], "test");
            fs::write(&path, b"broken")?;
            assert!(update(&path, Map::new()).is_err());
            assert_eq!(fs::read(&path)?, b"broken");
            Ok(())
        })();
        let _ = fs::remove_file(path);
        result
    }
}
