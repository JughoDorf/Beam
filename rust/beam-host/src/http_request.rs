use std::{borrow::Cow, ffi::c_void, slice};

use httparse::{EMPTY_HEADER, Header, Request, Status};

const MAX_HEADERS: usize = 128;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Framing {
    Empty,
    Fixed(u64),
    Chunked,
}

fn content_length(value: &[u8]) -> Option<u64> {
    let value = value.trim_ascii();
    if value.is_empty() || !value.iter().all(u8::is_ascii_digit) {
        return None;
    }
    std::str::from_utf8(value).ok()?.parse().ok()
}

fn framing(headers: &[Header<'_>]) -> Option<Framing> {
    let mut framing = Framing::Empty;
    for header in headers {
        if header.name.eq_ignore_ascii_case("content-length") {
            for value in header.value.split(|&byte| byte == b',') {
                let length = content_length(value)?;
                if framing != Framing::Empty && framing != Framing::Fixed(length) {
                    return None;
                }
                framing = Framing::Fixed(length);
            }
        } else if header.name.eq_ignore_ascii_case("transfer-encoding") {
            if framing != Framing::Empty || !header.value.eq_ignore_ascii_case(b"chunked") {
                return None;
            }
            framing = Framing::Chunked;
        }
    }
    Some(framing)
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct View {
    pub(super) data: *const u8,
    pub(super) len: usize,
}

impl View {
    const EMPTY: Self = Self {
        data: std::ptr::null(),
        len: 0,
    };

    fn new(bytes: &[u8]) -> Self {
        Self {
            data: bytes.as_ptr(),
            len: bytes.len(),
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct HeaderView {
    pub(super) name: View,
    pub(super) value: View,
}

#[repr(C)]
struct Head {
    method: View,
    path: View,
    query: View,
    length: u64,
    version: u8,
    body: u8,
}

type Output = unsafe extern "C" fn(*mut c_void, &Head, *const HeaderView, usize) -> bool;

/// The input is exactly the header, ending before any buffered body or next
/// request. Output views borrow this input until the callback returns.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_request_parse(
    data: *const u8,
    len: usize,
    context: *mut c_void,
    output: Output,
) -> bool {
    let input = unsafe { slice::from_raw_parts(data, len) };
    let mut storage = [EMPTY_HEADER; MAX_HEADERS];
    let mut request = Request::new(&mut storage);
    if request.parse(input) != Ok(Status::Complete(len)) {
        return false;
    }
    let (Some(method), Some(target), Some(version), Some(framing)) = (
        request.method,
        request.path,
        request.version,
        framing(request.headers),
    ) else {
        return false;
    };
    let (path, query) = target.split_once('?').unwrap_or((target, ""));
    let (body, length) = match framing {
        Framing::Empty => (0, 0),
        Framing::Fixed(length) => (1, length),
        Framing::Chunked => (2, 0),
    };
    let head = Head {
        method: View::new(method.as_bytes()),
        path: View::new(path.as_bytes()),
        query: View::new(query.as_bytes()),
        length,
        version,
        body,
    };
    let mut headers = [HeaderView {
        name: View::EMPTY,
        value: View::EMPTY,
    }; MAX_HEADERS];
    for (view, field) in headers.iter_mut().zip(request.headers.iter()) {
        *view = HeaderView {
            name: View::new(field.name.as_bytes()),
            value: View::new(field.value),
        };
    }
    unsafe { output(context, &head, headers.as_ptr(), request.headers.len()) }
}

fn decode_value(value: &[u8]) -> Cow<'_, [u8]> {
    if !value.iter().any(|byte| matches!(byte, b'+' | b'%')) {
        return Cow::Borrowed(value);
    }
    let mut decoded = Vec::with_capacity(value.len());
    let mut offset = 0;
    while offset < value.len() {
        let byte = value[offset];
        if byte == b'%' {
            if let Some(digits) = value.get(offset + 1..offset + 3) {
                if let (Some(high), Some(low)) = (
                    char::from(digits[0]).to_digit(16),
                    char::from(digits[1]).to_digit(16),
                ) {
                    decoded.push((high * 16 + low) as u8);
                    offset += 3;
                    continue;
                }
            }
        }
        decoded.push(if byte == b'+' { b' ' } else { byte });
        offset += 1;
    }
    Cow::Owned(decoded)
}

fn query_fields(query: &[u8]) -> impl Iterator<Item = (&[u8], Cow<'_, [u8]>)> {
    query.split(|&byte| byte == b'&').filter_map(|field| {
        let (name, value) = field
            .iter()
            .position(|&byte| byte == b'=')
            .map_or((field, &[][..]), |at| (&field[..at], &field[at + 1..]));
        // SimpleWeb exposes field names literally, preserving duplicates and
        // entry order, and decodes only the value.
        (!name.is_empty()).then(|| (name, decode_value(value)))
    })
}

type QueryOutput = unsafe extern "C" fn(*mut c_void, &HeaderView) -> bool;

/// Each field is borrowed only for the duration of its callback.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_query_parse(
    data: *const u8,
    len: usize,
    context: *mut c_void,
    output: QueryOutput,
) -> bool {
    if len == 0 {
        return true;
    }
    let query = unsafe { slice::from_raw_parts(data, len) };
    query_fields(query).all(|(name, value)| unsafe {
        output(
            context,
            &HeaderView {
                name: View::new(name),
                value: View::new(&value),
            },
        )
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse_framing(header_block: &[u8]) -> Option<Framing> {
        let mut headers = [EMPTY_HEADER; 12];
        let Status::Complete((_, parsed)) =
            httparse::parse_headers(header_block, &mut headers).ok()?
        else {
            return None;
        };
        framing(parsed)
    }

    #[test]
    fn selects_one_body_boundary_from_valid_lengths_and_transfer_encoding() {
        assert_eq!(parse_framing(b"\r\n"), Some(Framing::Empty));
        assert_eq!(
            parse_framing(b"content-length: 10, 10\r\nContent-Length: 010\r\n\r\n"),
            Some(Framing::Fixed(10))
        );
        assert_eq!(
            parse_framing(b"Transfer-Encoding: Chunked\r\n\r\n"),
            Some(Framing::Chunked)
        );
    }

    #[test]
    fn rejects_invalid_or_conflicting_body_boundaries() {
        for input in [
            &b"Content-Length: 20\r\nContent-Length: 10\r\n\r\n"[..],
            b"Content-Length: +10\r\n\r\n",
            b"Content-Length: 18446744073709551616\r\n\r\n",
            b"Content-Length: 10invalid\r\n\r\n",
            b"Transfer-Encoding: chunked\r\nContent-Length: 10\r\n\r\n",
        ] {
            assert_eq!(parse_framing(input), None);
        }
    }

    #[test]
    fn query_decodes_values_preserving_names_duplicates_and_empty_flags() {
        let fields: Vec<_> = query_fields(b"id=1&id=2&flag&k%79=%D0%90+a%2Bb%3Dc&=ignored")
            .map(|(name, value)| (name, value.into_owned()))
            .collect();
        assert_eq!(
            fields,
            [
                (&b"id"[..], b"1".to_vec()),
                (b"id", b"2".to_vec()),
                (b"flag", Vec::new()),
                (b"k%79", "А a+b=c".as_bytes().to_vec()),
            ]
        );
    }
}
