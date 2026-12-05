use std::{ffi::c_void, slice};

fn line_end(byte: u8) -> bool {
    matches!(byte, b'\r' | b'\n')
}

fn horizontal_space(byte: u8) -> bool {
    matches!(byte, b' ' | b'\t')
}

fn trim_end(bytes: &[u8]) -> &[u8] {
    let length = bytes
        .iter()
        .rposition(|&byte| !horizontal_space(byte))
        .map_or(0, |i| i + 1);
    &bytes[..length]
}

// Beam's multiline options contain JSON-like lists. Respect strings when
// matching the closing bracket and removing config comments.
fn list_value(bytes: &[u8]) -> Option<(usize, Vec<u8>)> {
    let mut value = Vec::new();
    let mut depth = 0usize;
    let mut quoted = false;
    let mut escaped = false;
    let mut comment = false;
    for (index, &byte) in bytes.iter().enumerate() {
        if comment {
            if !line_end(byte) {
                continue;
            }
            comment = false;
        }
        if quoted {
            if escaped {
                escaped = false;
            } else if byte == b'\\' {
                escaped = true;
            } else if byte == b'"' {
                quoted = false;
            }
        } else {
            match byte {
                b'[' => depth += 1,
                b']' => {
                    depth -= 1;
                    if depth == 0 {
                        value.push(byte);
                        return Some((index + 1, value));
                    }
                }
                b'"' => quoted = true,
                b'#' => {
                    comment = true;
                    continue;
                }
                _ => {}
            }
        }
        value.push(byte);
    }
    None
}

fn visit(mut bytes: &[u8], first_only: bool, mut emit: impl FnMut(&[u8], &[u8]) -> bool) -> bool {
    while let Some(first) = bytes
        .iter()
        .position(|&byte| !horizontal_space(byte) && !line_end(byte))
    {
        bytes = &bytes[first..];
        let line = bytes
            .iter()
            .position(|&byte| line_end(byte))
            .unwrap_or(bytes.len());
        let raw = &bytes[..line];
        let comment = raw.iter().position(|&byte| byte == b'#').unwrap_or(line);
        let field = &raw[..comment];
        let mut next = line;
        if let Some(eq) = field.iter().position(|&byte| byte == b'=') {
            let key = trim_end(&field[..eq]);
            let value = &field[eq + 1..];
            let first_value = value.iter().position(|&byte| !horizontal_space(byte));
            if !key.is_empty() && eq + 1 != line {
                if let Some(index) = first_value.filter(|&index| value[index] == b'[') {
                    let start = eq + 1 + index;
                    if let Some((used, value)) = list_value(&bytes[start..]) {
                        next = start + used;
                        if !emit(key, &value) {
                            return false;
                        }
                    } else {
                        // An unfinished list cannot contain another top-level option.
                        return true;
                    }
                } else if !emit(key, &value[first_value.unwrap_or(0)..]) {
                    return false;
                }
            }
        }
        if first_only {
            return true;
        }
        bytes = &bytes[next..];
    }
    true
}

type Emit = unsafe extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize) -> bool;

/// The input remains readable for the duration of the call. The callback
/// copies the fields synchronously and reports any exception by returning false.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_config_visit(
    input: *const u8,
    length: usize,
    first_only: bool,
    emit: Emit,
    context: *mut c_void,
) -> bool {
    if length == 0 {
        return true;
    }
    if input.is_null() || length > isize::MAX as usize {
        return false;
    }
    visit(
        unsafe { slice::from_raw_parts(input, length) },
        first_only,
        |key, value| unsafe {
            emit(
                context,
                key.as_ptr(),
                key.len(),
                value.as_ptr(),
                value.len(),
            )
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn collect(bytes: &[u8], first_only: bool) -> Vec<(Vec<u8>, Vec<u8>)> {
        let mut options = Vec::new();
        assert!(visit(bytes, first_only, |key, value| {
            options.push((key.to_vec(), value.to_vec()));
            true
        }));
        options
    }

    #[test]
    fn retains_comments_line_endings_and_first_override_semantics() {
        let options = collect(b"# comment\r\nkey = first  # tail\rkey=second\nempty=\r\nx=# empty\ny=  # spaced\nport=49300", false);
        assert_eq!(
            options,
            [
                (b"key".to_vec(), b"first  ".to_vec()),
                (b"key".to_vec(), b"second".to_vec()),
                (b"x".to_vec(), Vec::new()),
                (b"y".to_vec(), b"  ".to_vec()),
                (b"port".to_vec(), b"49300".to_vec()),
            ]
        );
        assert_eq!(
            collect(b"key=first\nkey=second", true),
            [(b"key".to_vec(), b"first".to_vec())]
        );
        assert!(collect(b"broken line\nkey=second", true).is_empty());
    }

    #[test]
    fn parses_multiline_lists_with_brackets_and_hashes_in_strings() {
        let options = collect(
            b"commands=[\r\n # ]\r\n {\"name\":\"[x] # test\",\"c\":[1,2]}\r\n]\nport=49300",
            false,
        );
        assert_eq!(
            options[0].1,
            b"[\r\n \r\n {\"name\":\"[x] # test\",\"c\":[1,2]}\r\n]"
        );
        assert_eq!(options[1].1, b"49300");
        assert!(collect(b"commands=[\nport=49300", false).is_empty());
    }
}
