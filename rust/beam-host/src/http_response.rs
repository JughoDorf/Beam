use std::{ffi::c_void, io::Write, slice};

use crate::http_request::{HeaderView, View};

fn response_head<'a>(
    status: &[u8],
    length: u64,
    close: bool,
    fields: impl Iterator<Item = (&'a [u8], &'a [u8])>,
) -> Vec<u8> {
    let mut result = Vec::with_capacity(256);
    result.extend_from_slice(b"HTTP/1.1 ");
    result.extend_from_slice(status);
    result.extend_from_slice(b"\r\n");
    let mut add_length = !close;
    for (name, value) in fields {
        add_length &= !(name.eq_ignore_ascii_case(b"content-length")
            || (name.eq_ignore_ascii_case(b"transfer-encoding")
                && value.eq_ignore_ascii_case(b"chunked"))
            || (name.eq_ignore_ascii_case(b"content-type")
                && value.eq_ignore_ascii_case(b"text/event-stream")));
        result.extend_from_slice(name);
        result.extend_from_slice(b": ");
        result.extend_from_slice(value);
        result.extend_from_slice(b"\r\n");
    }
    if add_length {
        write!(result, "Content-Length: {length}\r\n").expect("write into a Vec");
    }
    result.extend_from_slice(b"\r\n");
    result
}

type Output = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> bool;

/// All borrowed views are valid through this call and output copies its bytes
/// synchronously. The callback catches any native exception before returning.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_response_head(
    status: *const u8,
    status_len: usize,
    length: u64,
    close: bool,
    fields: *const HeaderView,
    count: usize,
    context: *mut c_void,
    output: Output,
) -> bool {
    let status = unsafe { slice::from_raw_parts(status, status_len) };
    let fields: &[HeaderView] = if count == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(fields, count) }
    };
    let head = response_head(
        status,
        length,
        close,
        fields
            .iter()
            .map(|field| unsafe { (field.name.bytes(), field.value.bytes()) }),
    );
    unsafe { output(context, head.as_ptr(), head.len()) }
}

impl View {
    unsafe fn bytes(&self) -> &[u8] {
        if self.len == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(self.data, self.len) }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preserves_order_bytes_and_automatic_length_for_regular_replies() {
        let fields = [
            (&b"X-Example"[..], &b"raw-\xff"[..]),
            (b"Set-Cookie", b"token=one"),
        ];
        assert_eq!(
            response_head(b"200 OK", 14, false, fields.into_iter()),
            b"HTTP/1.1 200 OK\r\nX-Example: raw-\xff\r\nSet-Cookie: token=one\r\nContent-Length: 14\r\n\r\n",
        );
    }

    #[test]
    fn retains_explicit_framing_and_existing_streaming_behavior() {
        for (name, value) in [
            (&b"content-length"[..], &b"99"[..]),
            (b"Transfer-Encoding", b"Chunked"),
            (b"Content-Type", b"text/event-stream"),
        ] {
            let expected = [b"HTTP/1.1 200 OK\r\n", name, b": ", value, b"\r\n\r\n"].concat();
            assert_eq!(
                response_head(b"200 OK", 10, false, [(name, value)].into_iter()),
                expected
            );
        }
        assert_eq!(
            response_head(b"200 OK", 10, true, std::iter::empty()),
            b"HTTP/1.1 200 OK\r\n\r\n"
        );
    }
}
