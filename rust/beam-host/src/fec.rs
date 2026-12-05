use beam_netcore::{
    audio_fec::{COEFFICIENTS as AUDIO_COEFFICIENTS, multiply},
    video_fec::{MAX_SHARDS, coefficient},
};
use std::slice;

const AUDIO_DATA: usize = 4;
const AUDIO_PARITY: usize = 2;

pub(crate) struct VideoLayout {
    pub(crate) parity: usize,
    pub(crate) percentage: usize,
}

pub(crate) fn video_layout(data: usize, percentage: usize, minimum: usize) -> Option<VideoLayout> {
    if data == 0 || percentage > u8::MAX as usize {
        return None;
    }
    if percentage == 0 {
        return Some(VideoLayout {
            parity: 0,
            percentage: 0,
        });
    }
    let maximum = MAX_SHARDS.checked_sub(data)?;
    let limit = (maximum * 100 / data).min(u8::MAX as usize);
    let mut percentage = percentage.min(limit);
    let target = minimum.min(maximum);
    if target > (data * percentage).div_ceil(100) {
        // Moonlight derives the parity count from the advertised byte.
        // Some shard counts have no exact percentage, so round up when
        // the resulting block still fits the protocol limit.
        let preferred = target * 100 / data;
        let first_at_target = (target - 1) * 100 / data + 1;
        percentage = preferred.max(first_at_target).min(limit);
    }
    Some(VideoLayout {
        parity: (data * percentage).div_ceil(100),
        percentage,
    })
}

struct Product {
    low: [u8; 16],
    high: [u8; 16],
}

static PRODUCTS: [Product; 256] = {
    let mut products = [const {
        Product {
            low: [0; 16],
            high: [0; 16],
        }
    }; 256];
    let mut factor = 0;
    while factor < products.len() {
        let mut nibble = 0;
        while nibble < 16 {
            products[factor].low[nibble] = multiply(factor as u8, nibble as u8);
            products[factor].high[nibble] = multiply(factor as u8, (nibble as u8) << 4);
            nibble += 1;
        }
        factor += 1;
    }
    products
};

#[derive(Clone, Copy)]
enum Matrix {
    Video(usize),
    Audio,
}

impl Matrix {
    #[inline]
    fn coefficient(self, row: usize, column: usize) -> u8 {
        match self {
            // Systematic Cauchy matrix used by the Moonlight video wire format.
            Self::Video(parity) => coefficient(parity, row, column),
            Self::Audio => AUDIO_COEFFICIENTS[row][column],
        }
    }
}

type Encode = unsafe fn(&[*mut u8], &[*mut u8], usize, Matrix);

// Every output is independent. A parity row can read all data shards and never
// needs a heap allocation or a saved matrix.
#[inline(always)]
unsafe fn encode_rows(
    data: &[*mut u8],
    parity: &[*mut u8],
    bytes: usize,
    matrix: Matrix,
    mut accumulate: impl FnMut(&mut [u8], &[u8], u8),
) {
    for (row, &target) in parity.iter().enumerate() {
        unsafe { std::ptr::write_bytes(target, 0, bytes) };
        let output = unsafe { slice::from_raw_parts_mut(target, bytes) };
        for (column, &source) in data.iter().enumerate() {
            let input = unsafe { slice::from_raw_parts(source, bytes) };
            accumulate(output, input, matrix.coefficient(row, column));
        }
    }
}

#[inline(always)]
fn accumulate_scalar(out: &mut [u8], input: &[u8], product: &Product) {
    for (dst, &byte) in out.iter_mut().zip(input) {
        *dst ^= product.low[usize::from(byte & 0x0f)] ^ product.high[usize::from(byte >> 4)];
    }
}

unsafe fn encode_scalar(data: &[*mut u8], parity: &[*mut u8], bytes: usize, matrix: Matrix) {
    unsafe {
        encode_rows(data, parity, bytes, matrix, |out, input, coefficient| {
            accumulate_scalar(out, input, &PRODUCTS[usize::from(coefficient)]);
        });
    }
}

#[cfg(target_arch = "x86_64")]
mod simd {
    use super::*;
    use std::arch::x86_64::*;

    // The tables repeat per 128-bit lane. Mask after the word shift so the
    // adjacent byte never contributes to the high nibble of the current byte.
    macro_rules! encoder {
        ($name:ident, $features:literal, $width:literal, $broadcast:expr, $load:ident,
         $store:ident, $mask:ident, $and:ident, $shift:ident, $shuffle:ident, $xor:ident) => {
            #[target_feature(enable = $features)]
            pub(super) unsafe fn $name(
                data: &[*mut u8],
                parity: &[*mut u8],
                bytes: usize,
                matrix: Matrix,
            ) {
                let mask = $mask(15);
                let vector_bytes = bytes / $width * $width;
                unsafe {
                    encode_rows(data, parity, bytes, matrix, |out, input, coefficient| {
                        let table = &PRODUCTS[usize::from(coefficient)];
                        let lo = ($broadcast)(_mm_loadu_si128(table.low.as_ptr().cast()));
                        let hi = ($broadcast)(_mm_loadu_si128(table.high.as_ptr().cast()));
                        let src = input.as_ptr();
                        let dst = out.as_mut_ptr();
                        for offset in (0..vector_bytes).step_by($width) {
                            let value = $load(src.add(offset).cast());
                            let low = $shuffle(lo, $and(value, mask));
                            let high = $shuffle(hi, $and($shift::<4>(value), mask));
                            let target = dst.add(offset).cast();
                            $store(target, $xor($load(target), $xor(low, high)));
                        }
                        accumulate_scalar(&mut out[vector_bytes..], &input[vector_bytes..], table);
                    });
                }
            }
        };
    }

    encoder!(
        ssse3,
        "ssse3",
        16,
        |table| table,
        _mm_loadu_si128,
        _mm_storeu_si128,
        _mm_set1_epi8,
        _mm_and_si128,
        _mm_srli_epi64,
        _mm_shuffle_epi8,
        _mm_xor_si128
    );
    encoder!(
        avx2,
        "avx2",
        32,
        _mm256_broadcastsi128_si256,
        _mm256_loadu_si256,
        _mm256_storeu_si256,
        _mm256_set1_epi8,
        _mm256_and_si256,
        _mm256_srli_epi64,
        _mm256_shuffle_epi8,
        _mm256_xor_si256
    );
    encoder!(
        avx512,
        "avx512f,avx512bw",
        64,
        _mm512_broadcast_i32x4,
        _mm512_loadu_si512,
        _mm512_storeu_si512,
        _mm512_set1_epi8,
        _mm512_and_si512,
        _mm512_srli_epi64,
        _mm512_shuffle_epi8,
        _mm512_xor_si512
    );
}

fn encoder() -> Encode {
    #[cfg(target_arch = "x86_64")]
    {
        if is_x86_feature_detected!("avx512bw") && is_x86_feature_detected!("avx512f") {
            return simd::avx512;
        }
        if is_x86_feature_detected!("avx2") {
            return simd::avx2;
        }
        if is_x86_feature_detected!("ssse3") {
            return simd::ssse3;
        }
    }
    encode_scalar
}

unsafe fn encode(
    shards: *const *mut u8,
    data: usize,
    parity: usize,
    bytes: usize,
    matrix: Matrix,
) -> bool {
    let Some(count) = data
        .checked_add(parity)
        .filter(|&count| count <= MAX_SHARDS)
    else {
        return false;
    };
    if data == 0 || parity == 0 || bytes == 0 || bytes > isize::MAX as usize || shards.is_null() {
        return false;
    }
    let shards = unsafe { slice::from_raw_parts(shards, count) };
    if shards.iter().any(|p| p.is_null()) {
        return false;
    }
    let (data, parity) = shards.split_at(data);
    unsafe { encoder()(data, parity, bytes, matrix) };
    true
}

/// # Safety
/// The array must contain `data + parity` pointers to disjoint `bytes`-byte
/// shards. The data must be readable and the parity buffers writable.
pub(crate) unsafe fn encode_video(
    shards: *const *mut u8,
    data: usize,
    parity: usize,
    bytes: usize,
) -> bool {
    unsafe { encode(shards, data, parity, bytes, Matrix::Video(parity)) }
}

pub fn encode_audio<const CAPACITY: usize>(
    shards: &mut [[u8; CAPACITY]; AUDIO_DATA + AUDIO_PARITY],
    bytes: usize,
) {
    assert!(bytes <= CAPACITY);
    let pointers = shards.each_mut().map(|shard| shard.as_mut_ptr());
    let (data, parity) = pointers.split_at(AUDIO_DATA);
    unsafe { encoder()(data, parity, bytes, Matrix::Audio) };
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn count_always_matches_the_advertised_percentage() {
        for data in 1..=MAX_SHARDS {
            for nominal in [1, 10, 20, 100, 255] {
                for minimum in [0, 1, 2, 5, 20, 255, usize::MAX] {
                    let layout = video_layout(data, nominal, minimum).unwrap();
                    assert!(data + layout.parity <= MAX_SHARDS);
                    assert!(layout.percentage <= 255);
                    assert_eq!(layout.parity, (data * layout.percentage).div_ceil(100));
                }
            }
        }
        let tiny = video_layout(1, 20, 2).unwrap();
        assert_eq!((tiny.parity, tiny.percentage), (2, 200));
        let rounded = video_layout(130, 1, 5).unwrap();
        assert_eq!((rounded.parity, rounded.percentage), (6, 4));
        let disabled = video_layout(800, 0, 8).unwrap();
        assert_eq!((disabled.parity, disabled.percentage), (0, 0));
    }

    #[test]
    fn rejects_invalid_shard_count_before_accessing_buffers() {
        assert!(!unsafe { encode_video(std::ptr::null(), 250, 6, 1408) });
        assert!(!unsafe { encode_video(std::ptr::null(), usize::MAX, 2, 1408) });
    }

    #[test]
    fn cpu_variants_match_the_field_polynomial_with_unaligned_lengths() {
        let mut variants: Vec<Encode> = vec![encode_scalar, encoder()];
        #[cfg(target_arch = "x86_64")]
        if is_x86_feature_detected!("ssse3") {
            variants.push(simd::ssse3);
        }
        const SIZE: usize = 1391;
        for (data, parity, matrix) in [(19, 6, Matrix::Video(6)), (4, 2, Matrix::Audio)] {
            let mut shards: Vec<Vec<u8>> = (0..data + parity)
                .map(|shard| {
                    (0..SIZE + 1)
                        .map(|offset| (shard * 17 + offset * 29 + offset / 9) as u8)
                        .collect()
                })
                .collect();
            let expected: Vec<Vec<u8>> = (0..parity)
                .map(|row| {
                    (1..=SIZE)
                        .map(|offset| {
                            (0..data).fold(0, |value, col| {
                                value ^ multiply(shards[col][offset], matrix.coefficient(row, col))
                            })
                        })
                        .collect()
                })
                .collect();
            let pointers: Vec<_> = shards
                .iter_mut()
                .map(|shard| shard[1..].as_mut_ptr())
                .collect();
            for variant in &variants {
                unsafe { variant(&pointers[..data], &pointers[data..], SIZE, matrix) };
                for (shard, expected) in shards[data..].iter().zip(&expected) {
                    assert_eq!(&shard[1..], expected);
                }
            }
        }
    }
}
