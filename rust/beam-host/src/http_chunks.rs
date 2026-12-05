use std::slice;

use httparse::{EMPTY_HEADER, Status};

const MAX_METADATA: usize = 64 * 1024;

#[derive(Default)]
enum ChunkDecoder {
    #[default]
    Size,
    Data(u64),
    Terminator,
    Trailers,
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum State {
    More,
    Data,
    Done,
    Invalid,
    TooLarge,
}

#[repr(C)]
#[derive(Debug, PartialEq, Eq)]
struct Step {
    consumed: usize,
    data_offset: usize,
    data_len: usize,
    state: State,
}

impl Step {
    fn status(state: State, consumed: usize) -> Self {
        Self {
            consumed,
            data_offset: 0,
            data_len: 0,
            state,
        }
    }
}

impl ChunkDecoder {
    fn advance(&mut self, input: &[u8], limit: usize) -> Step {
        let mut read = 0;
        loop {
            let pending = &input[read..];
            let metadata = &pending[..pending.len().min(MAX_METADATA)];
            match self {
                Self::Size
                    if pending
                        .first()
                        .is_some_and(|byte| !byte.is_ascii_hexdigit()) =>
                {
                    return Step::status(State::Invalid, read);
                }
                Self::Size => match httparse::parse_chunk_size(metadata) {
                    Ok(Status::Complete((len, size))) if size > limit as u64 => {
                        return Step::status(State::TooLarge, read + len);
                    }
                    Ok(Status::Complete((len, 0))) => {
                        read += len;
                        *self = Self::Trailers;
                    }
                    Ok(Status::Complete((len, size))) => {
                        read += len;
                        *self = Self::Data(size);
                    }
                    Ok(Status::Partial) if pending.len() < MAX_METADATA => break,
                    _ => return Step::status(State::Invalid, read),
                },
                Self::Data(remaining) => {
                    let len = (*remaining).min(pending.len() as u64) as usize;
                    if len == 0 {
                        break;
                    }
                    *remaining -= len as u64;
                    if *remaining == 0 {
                        *self = Self::Terminator;
                    }
                    return Step {
                        consumed: read + len,
                        data_offset: read,
                        data_len: len,
                        state: State::Data,
                    };
                }
                Self::Terminator => match pending {
                    [b'\r', b'\n', ..] => {
                        read += 2;
                        *self = Self::Size;
                    }
                    [] | [b'\r'] => break,
                    _ => return Step::status(State::Invalid, read),
                },
                Self::Trailers => {
                    // Trailer fields cannot influence the previously parsed
                    // request headers or its authorization.
                    let mut fields = [EMPTY_HEADER; 128];
                    match httparse::parse_headers(metadata, &mut fields) {
                        Ok(Status::Complete((len, _))) => {
                            return Step::status(State::Done, read + len);
                        }
                        Ok(Status::Partial) if pending.len() < MAX_METADATA => break,
                        _ => return Step::status(State::Invalid, read),
                    }
                }
            }
        }
        Step::status(State::More, read)
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_http_chunks_open() -> *mut ChunkDecoder {
    Box::into_raw(Box::new(ChunkDecoder::default()))
}

/// The handle is exclusively owned by the caller.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_chunks_close(decoder: *mut ChunkDecoder) {
    drop(unsafe { Box::from_raw(decoder) });
}

/// The input is valid for this call. The returned offsets refer to that input.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_chunks_step(
    decoder: &mut ChunkDecoder,
    data: *const u8,
    len: usize,
    remaining_body: usize,
    step: &mut Step,
) {
    let input = unsafe { slice::from_raw_parts(data, len) };
    *step = decoder.advance(input, remaining_body);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preserves_bytes_for_the_next_request_after_split_chunks_and_trailers() {
        let mut decoder = ChunkDecoder::default();
        assert_eq!(decoder.advance(b"4\r", 64), Step::status(State::More, 0));
        let first = decoder.advance(b"4\r\nab", 64);
        assert_eq!(
            (
                first.state,
                first.consumed,
                first.data_offset,
                first.data_len
            ),
            (State::Data, 5, 3, 2)
        );
        let second = decoder.advance(b"cd\r\n0\r\n", 62);
        assert_eq!((second.state, second.data_len), (State::Data, 2));
        assert_eq!(
            decoder.advance(b"\r\n0\r\nX-Trace: incompl", 60),
            Step::status(State::More, 5)
        );
        let tail = b"X-Trace: complete\r\n\r\nGET /next HTTP/1.1\r\n\r\n";
        let done = decoder.advance(tail, 60);
        assert_eq!(done.state, State::Done);
        assert_eq!(&tail[done.consumed..], b"GET /next HTTP/1.1\r\n\r\n");
    }

    #[test]
    fn checks_payload_limits_and_chunk_terminators() {
        let mut decoder = ChunkDecoder::default();
        assert_eq!(decoder.advance(b"\r\n", 4).state, State::Invalid);
        assert_eq!(decoder.advance(b"5\r\n", 4).state, State::TooLarge);
        assert_eq!(decoder.advance(b"1\r\na", 4).state, State::Data);
        assert_eq!(decoder.advance(b"\r", 3).state, State::More);
        assert_eq!(decoder.advance(b"\rX", 3).state, State::Invalid);
    }
}
