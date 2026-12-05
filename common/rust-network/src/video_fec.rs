use crate::audio_fec::{inverse, multiply};

pub const MAX_SHARDS: usize = 255;

const INVERSE: [u8; 256] = {
    let mut values = [0; 256];
    let mut i = 1;
    while i < values.len() {
        values[i] = inverse(i as u8);
        i += 1;
    }
    values
};

/// A coefficient from the systematic Cauchy matrix used by GameStream video.
#[inline]
pub fn coefficient(parity: usize, row: usize, column: usize) -> u8 {
    INVERSE[(parity + column) ^ row]
}

const PRODUCTS: [[[u8; 16]; 2]; 256] = {
    let mut values = [[[0; 16]; 2]; 256];
    let mut factor = 0;
    while factor < values.len() {
        let mut nibble = 0;
        while nibble < 16 {
            values[factor][0][nibble] = multiply(factor as u8, nibble as u8);
            values[factor][1][nibble] = multiply(factor as u8, (nibble as u8) << 4);
            nibble += 1;
        }
        factor += 1;
    }
    values
};

fn accumulate_scalar(output: &mut [u8], input: &[u8], factor: u8) {
    let [low, high] = &PRODUCTS[usize::from(factor)];
    for (dst, &src) in output.iter_mut().zip(input) {
        *dst ^= low[usize::from(src & 15)] ^ high[usize::from(src >> 4)];
    }
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "avx2")]
unsafe fn accumulate_avx2(output: &mut [u8], input: &[u8], factor: u8) {
    use std::arch::x86_64::*;
    let [low, high] = &PRODUCTS[usize::from(factor)];
    let size = output.len().min(input.len());
    let aligned = size / 32 * 32;
    unsafe {
        let low = _mm256_broadcastsi128_si256(_mm_loadu_si128(low.as_ptr().cast()));
        let high = _mm256_broadcastsi128_si256(_mm_loadu_si128(high.as_ptr().cast()));
        let mask = _mm256_set1_epi8(15);
        for offset in (0..aligned).step_by(32) {
            let value = _mm256_loadu_si256(input.as_ptr().add(offset).cast());
            let dst = output.as_mut_ptr().add(offset).cast();
            let product_low = _mm256_shuffle_epi8(low, _mm256_and_si256(value, mask));
            let product_high =
                _mm256_shuffle_epi8(high, _mm256_and_si256(_mm256_srli_epi16::<4>(value), mask));
            _mm256_storeu_si256(
                dst,
                _mm256_xor_si256(
                    _mm256_loadu_si256(dst),
                    _mm256_xor_si256(product_low, product_high),
                ),
            );
        }
    }
    accumulate_scalar(&mut output[aligned..], &input[aligned..], factor);
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "ssse3")]
unsafe fn accumulate_ssse3(output: &mut [u8], input: &[u8], factor: u8) {
    use std::arch::x86_64::*;
    let [low, high] = &PRODUCTS[usize::from(factor)];
    let size = output.len().min(input.len());
    let aligned = size / 16 * 16;
    unsafe {
        let low = _mm_loadu_si128(low.as_ptr().cast());
        let high = _mm_loadu_si128(high.as_ptr().cast());
        let mask = _mm_set1_epi8(15);
        for offset in (0..aligned).step_by(16) {
            let value = _mm_loadu_si128(input.as_ptr().add(offset).cast());
            let dst = output.as_mut_ptr().add(offset).cast();
            let product_low = _mm_shuffle_epi8(low, _mm_and_si128(value, mask));
            let product_high =
                _mm_shuffle_epi8(high, _mm_and_si128(_mm_srli_epi16::<4>(value), mask));
            _mm_storeu_si128(
                dst,
                _mm_xor_si128(
                    _mm_loadu_si128(dst),
                    _mm_xor_si128(product_low, product_high),
                ),
            );
        }
    }
    accumulate_scalar(&mut output[aligned..], &input[aligned..], factor);
}

fn scale_scalar(row: &mut [u8], factor: u8) {
    if factor == 1 {
        return;
    }
    let [low, high] = &PRODUCTS[usize::from(factor)];
    for byte in row {
        *byte = low[usize::from(*byte & 15)] ^ high[usize::from(*byte >> 4)];
    }
}

#[cfg(target_arch = "x86_64")]
#[target_feature(enable = "avx2")]
unsafe fn scale_avx2(output: &mut [u8], factor: u8) {
    use std::arch::x86_64::*;
    if factor == 1 {
        return;
    }
    let [low, high] = &PRODUCTS[usize::from(factor)];
    let aligned = output.len() / 32 * 32;
    unsafe {
        let low = _mm256_broadcastsi128_si256(_mm_loadu_si128(low.as_ptr().cast()));
        let high = _mm256_broadcastsi128_si256(_mm_loadu_si128(high.as_ptr().cast()));
        let mask = _mm256_set1_epi8(15);
        for offset in (0..aligned).step_by(32) {
            let dst = output.as_mut_ptr().add(offset).cast();
            let value = _mm256_loadu_si256(dst);
            let product_low = _mm256_shuffle_epi8(low, _mm256_and_si256(value, mask));
            let product_high =
                _mm256_shuffle_epi8(high, _mm256_and_si256(_mm256_srli_epi16::<4>(value), mask));
            _mm256_storeu_si256(dst, _mm256_xor_si256(product_low, product_high));
        }
    }
    scale_scalar(&mut output[aligned..], factor);
}

/// Restore missing data shards using received data and parity. Each slot must
/// have the same length. Absent parity slots may be empty.
pub fn recover(shards: &mut [&mut [u8]], data: usize, marks: &[u8]) -> bool {
    if data == 0 || data >= shards.len() || shards.len() > MAX_SHARDS || shards.len() != marks.len()
    {
        return false;
    }
    let (known, parity_marks) = marks.split_at(data);
    let count = known.iter().filter(|&&mark| mark != 0).count();
    let parity = parity_marks.len();
    if count == 0 {
        return true;
    }
    if count > parity_marks.iter().filter(|&&mark| mark == 0).count() {
        return false;
    }
    let size = shards[0].len();
    if size == 0
        || shards
            .iter()
            .zip(marks)
            .enumerate()
            .any(|(index, (shard, &mark))| (index < data || mark == 0) && shard.len() != size)
    {
        return false;
    }

    let mut columns = [0; MAX_SHARDS / 2];
    let missing = &mut columns[..count];
    for (slot, index) in missing
        .iter_mut()
        .zip((0..data).filter(|&index| known[index] != 0))
    {
        *slot = index;
    }
    let mut small = [0; 64];
    let mut large = Vec::new();
    let matrix = if count * count <= small.len() {
        &mut small[..count * count]
    } else {
        if large.try_reserve_exact(count * count).is_err() {
            return false;
        }
        large.resize(count * count, 0);
        large.as_mut_slice()
    };
    let accumulate: unsafe fn(&mut [u8], &[u8], u8) = accumulate_scalar;
    let scale: unsafe fn(&mut [u8], u8) = scale_scalar;
    #[cfg(target_arch = "x86_64")]
    let (accumulate, scale) = if is_x86_feature_detected!("avx2") {
        (
            accumulate_avx2 as unsafe fn(&mut [u8], &[u8], u8),
            scale_avx2 as unsafe fn(&mut [u8], u8),
        )
    } else if is_x86_feature_detected!("ssse3") {
        (accumulate_ssse3 as unsafe fn(&mut [u8], &[u8], u8), scale)
    } else {
        (accumulate, scale)
    };
    let (data_shards, parity_shards) = shards.split_at_mut(data);

    // Subtract the known data from the selected parity rows. Missing data
    // buffers hold the resulting equations until elimination is complete.
    for (position, row) in (0..parity)
        .filter(|&row| parity_marks[row] == 0)
        .take(count)
        .enumerate()
    {
        let target = missing[position];
        for (entry, &column) in matrix[position * count..][..count]
            .iter_mut()
            .zip(missing.iter())
        {
            *entry = coefficient(parity, row, column);
        }
        let (before, rest) = data_shards.split_at_mut(target);
        let (output, after) = rest.split_first_mut().unwrap();
        output.copy_from_slice(parity_shards[row]);
        for (column, input) in before
            .iter()
            .zip(&known[..target])
            .chain(after.iter().zip(&known[target + 1..]))
            .enumerate()
        {
            let (input, &mark) = input;
            if mark == 0 {
                let column = if column < target { column } else { column + 1 };
                unsafe { accumulate(output, input, coefficient(parity, row, column)) };
            }
        }
    }

    // Every square submatrix of this Cauchy matrix is nonsingular, including
    // the leading minors, so elimination does not need row swaps.
    for pivot in 0..count {
        let (_, lower) = matrix.split_at_mut(pivot * count);
        let (pivot_row, lower) = lower.split_at_mut(count);
        let factor = INVERSE[usize::from(pivot_row[pivot])];
        if factor == 0 {
            return false;
        }
        let (_, rest) = data_shards.split_at_mut(missing[pivot]);
        let (source, after) = rest.split_first_mut().unwrap();
        scale_scalar(&mut pivot_row[pivot..], factor);
        unsafe { scale(source, factor) };
        for (row, &index) in lower.chunks_exact_mut(count).zip(&missing[pivot + 1..]) {
            let coefficient = row[pivot];
            if coefficient != 0 {
                unsafe {
                    accumulate(&mut row[pivot..], &pivot_row[pivot..], coefficient);
                    accumulate(after[index - missing[pivot] - 1], source, coefficient);
                }
            }
        }
    }
    for pivot in (1..count).rev() {
        let (before, rest) = data_shards.split_at_mut(missing[pivot]);
        let source = &rest[0];
        for (row, &index) in missing[..pivot].iter().enumerate() {
            let coefficient = matrix[row * count + pivot];
            if coefficient != 0 {
                unsafe { accumulate(before[index], source, coefficient) };
            }
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovers_mixed_losses_with_short_and_large_matrices() {
        for (data, parity, missing) in [
            (4, 3, vec![0, 2, 4]),
            (190, 65, vec![15, 187, 192]),
            (42, 12, (1..11).collect()),
            (126, 129, (0..126).collect()),
        ] {
            let size = if data > 100 { 151 } else { 1391 };
            let expected: Vec<Vec<u8>> = (0..data)
                .map(|column| {
                    (0..size)
                        .map(|offset| (column * 21 + offset * (column + 11)) as u8)
                        .collect()
                })
                .collect();
            let mut packets = expected.clone();
            for row in 0..parity {
                let mut packet = vec![0; size];
                for (column, input) in expected.iter().enumerate() {
                    accumulate_scalar(&mut packet, input, coefficient(parity, row, column));
                }
                packets.push(packet);
            }
            let mut marks = vec![0; data + parity];
            for index in missing {
                marks[index] = 1;
                if index < data {
                    packets[index].fill(0x99);
                } else {
                    packets[index].clear();
                }
            }
            let mut shards: Vec<_> = packets.iter_mut().map(Vec::as_mut_slice).collect();
            assert!(recover(&mut shards, data, &marks));
            assert_eq!(packets[..data], expected);
        }
    }

    #[test]
    fn rejects_insufficient_parity_without_touching_packets() {
        let mut data = [1u8];
        assert!(!recover(&mut [&mut data, &mut []], 1, &[1, 1]));
        assert_eq!(data, [1]);
    }
}
