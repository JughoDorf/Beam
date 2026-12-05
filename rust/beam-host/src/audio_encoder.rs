use std::{ffi::c_void, ptr::NonNull, slice};

const BAD_ARGUMENT: i32 = -1;
const INTERNAL_ERROR: i32 = -3;
const RESTRICTED_LOW_DELAY: i32 = 2051;
const SET_BITRATE: i32 = 4002;
const SET_VBR: i32 = 4006;

#[repr(C)]
struct Opus {
    create: unsafe extern "C" fn(i32, i32, i32, i32, *const u8, i32, *mut i32) -> *mut c_void,
    configure: unsafe extern "C" fn(*mut c_void, i32, ...) -> i32,
    encode: unsafe extern "C" fn(*mut c_void, *const f32, i32, *mut u8, i32) -> i32,
    destroy: unsafe extern "C" fn(*mut c_void),
}

#[repr(C)]
struct Format {
    rate: i32,
    channels: i32,
    streams: i32,
    coupled: i32,
    bitrate: i32,
    frame_samples: i32,
}

impl Format {
    fn input_len(&self) -> Option<usize> {
        if !matches!(self.rate, 8000 | 12000 | 16000 | 24000 | 48000)
            || !(1..=8).contains(&self.channels)
            || !(1..=self.channels).contains(&self.streams)
            || !(0..=self.streams).contains(&self.coupled)
            || self.streams + self.coupled != self.channels
            || self.bitrate <= 0
            || !(self.rate / 400..=self.rate * 3 / 50).contains(&self.frame_samples)
        {
            return None;
        }
        Some((self.frame_samples * self.channels) as usize)
    }
}

struct Encoder {
    handle: NonNull<c_void>,
    encode: unsafe extern "C" fn(*mut c_void, *const f32, i32, *mut u8, i32) -> i32,
    destroy: unsafe extern "C" fn(*mut c_void),
    frame_samples: i32,
    input_len: usize,
}

impl Drop for Encoder {
    fn drop(&mut self) {
        unsafe { (self.destroy)(self.handle.as_ptr()) }
    }
}

/// The API functions remain valid while the encoder is live. `mapping`
/// contains `format.channels` bytes when the format is valid.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_opus_encoder_create(
    opus: &Opus,
    format: &Format,
    mapping: *const u8,
    error: &mut i32,
) -> *mut Encoder {
    *error = BAD_ARGUMENT;
    let Some(input_len) = format.input_len() else {
        return std::ptr::null_mut();
    };
    if mapping.is_null() {
        return std::ptr::null_mut();
    }
    let mapping = unsafe { slice::from_raw_parts(mapping, format.channels as usize) };
    if mapping
        .iter()
        .any(|&channel| channel >= format.channels as u8)
    {
        return std::ptr::null_mut();
    }
    let handle = unsafe {
        (opus.create)(
            format.rate,
            format.channels,
            format.streams,
            format.coupled,
            mapping.as_ptr(),
            RESTRICTED_LOW_DELAY,
            error,
        )
    };
    let Some(handle) = NonNull::new(handle) else {
        return std::ptr::null_mut();
    };
    let encoder = Encoder {
        handle,
        encode: opus.encode,
        destroy: opus.destroy,
        frame_samples: format.frame_samples,
        input_len,
    };
    for (request, value) in [(SET_BITRATE, format.bitrate), (SET_VBR, 0)] {
        *error = unsafe { (opus.configure)(handle.as_ptr(), request, value) };
        if *error != 0 {
            return std::ptr::null_mut();
        }
    }
    Box::into_raw(Box::new(encoder))
}

/// The unconsumed encoder and disjoint PCM and output buffers belong to the
/// caller. Buffers must contain their declared number of samples or bytes.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_opus_encode(
    encoder: &mut Encoder,
    pcm: *const f32,
    pcm_len: usize,
    output: *mut u8,
    capacity: i32,
) -> i32 {
    if pcm.is_null() || output.is_null() || pcm_len != encoder.input_len || capacity <= 0 {
        return BAD_ARGUMENT;
    }
    let size = unsafe {
        (encoder.encode)(
            encoder.handle.as_ptr(),
            pcm,
            encoder.frame_samples,
            output,
            capacity,
        )
    };
    if size == 0 || size > capacity {
        INTERNAL_ERROR
    } else {
        size
    }
}

/// The caller transfers the encoder returned by `beam_opus_encoder_create`.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_opus_encoder_free(encoder: *mut Encoder) {
    drop(unsafe { Box::from_raw(encoder) });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checks_interleaved_pcm_size_for_stereo_and_surround() {
        let mut format = Format {
            rate: 48000,
            channels: 2,
            streams: 1,
            coupled: 1,
            bitrate: 96_000,
            frame_samples: 240,
        };
        assert_eq!(format.input_len(), Some(480));
        format.channels = 8;
        format.streams = 5;
        format.coupled = 3;
        assert_eq!(format.input_len(), Some(1920));
        format.coupled = 2;
        assert_eq!(format.input_len(), None);
        format.frame_samples = i32::MAX;
        assert_eq!(format.input_len(), None);
    }
}
