use std::{
    ffi::c_void,
    fs,
    io::{ErrorKind, Write},
    path::Path,
};

use crate::{server_info::Text, state_file};

type CopyData = extern "C" fn(*mut c_void, *const u8, usize) -> bool;

unsafe fn read_path(value: &Text) -> Option<&Path> {
    if value.is_missing() {
        return None;
    }
    let path = unsafe { value.read() }.ok()?;
    (!path.is_empty()).then(|| Path::new(path))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_state_store(path: Text, data: Text) -> bool {
    let Some(path) = (unsafe { read_path(&path) }) else {
        return false;
    };
    if data.is_missing() {
        return false;
    }
    state_file::replace(path, |file| file.write_all(unsafe { data.bytes() })).is_ok()
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_state_load(
    path: Text,
    context: *mut c_void,
    copy: CopyData,
) -> bool {
    let Some(path) = (unsafe { read_path(&path) }) else {
        return false;
    };
    match fs::read(path) {
        Ok(data) => data.is_empty() || copy(context, data.as_ptr(), data.len()),
        Err(error) => error.kind() == ErrorKind::NotFound,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_state_clear(path: Text) -> bool {
    let Some(path) = (unsafe { read_path(&path) }) else {
        return false;
    };
    match fs::remove_file(path) {
        Ok(()) => true,
        Err(error) => error.kind() == ErrorKind::NotFound,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{io, slice};

    extern "C" fn copy(context: *mut c_void, bytes: *const u8, size: usize) -> bool {
        let output = unsafe { &mut *context.cast::<Vec<u8>>() };
        output.extend_from_slice(unsafe { slice::from_raw_parts(bytes, size) });
        true
    }

    #[test]
    fn display_state_reads_the_legacy_bytes_and_replaces_them_without_reformatting()
    -> io::Result<()> {
        let name = format!("Мониторы-{}.state", crate::accounts::random_hex::<16>()?);
        let file = std::env::temp_dir().join(name);
        let name = file
            .to_str()
            .ok_or_else(|| io::Error::other("non-UTF-8 temp path"))?;
        let path = Text::view(name.as_bytes());
        let result = (|| {
            let mut output: Vec<u8> = Vec::new();
            let mut load = || {
                output.clear();
                assert!(unsafe { beam_display_state_load(path, (&raw mut output).cast(), copy) });
                output.clone()
            };
            assert!(load().is_empty());

            let original = b"  {\"legacy\": true}\r\n";
            fs::write(&file, original)?;
            assert_eq!(load(), original);

            let replacement = b"{\"replacement\": [1, 2]}";
            assert!(unsafe { beam_display_state_store(path, Text::view(replacement)) });
            assert_eq!(load(), replacement);
            assert!(unsafe { beam_display_state_clear(path) });
            assert!(unsafe { beam_display_state_clear(path) });
            assert!(load().is_empty());
            Ok(())
        })();
        let _ = fs::remove_file(file);
        result
    }
}
