//! The GameStream audio block uses four data shards and two parity shards.

pub const DATA_SHARDS: usize = 4;
pub const TOTAL_SHARDS: usize = 6;
pub const COEFFICIENTS: [[u8; DATA_SHARDS]; TOTAL_SHARDS - DATA_SHARDS] =
    [[0x77, 0x40, 0x38, 0x0e], [0xc7, 0xa7, 0x0d, 0x6c]];

pub const fn multiply(mut a: u8, mut b: u8) -> u8 {
    let mut result = 0;
    while b != 0 {
        if b & 1 != 0 {
            result ^= a;
        }
        let carry = a & 0x80;
        a <<= 1;
        if carry != 0 {
            a ^= 0x1d; // GF(256) polynomial x^8 + x^4 + x^3 + x^2 + 1.
        }
        b >>= 1;
    }
    result
}

pub const fn inverse(mut base: u8) -> u8 {
    let mut result = 1;
    let mut power = 254;
    while power != 0 {
        if power & 1 != 0 {
            result = multiply(result, base);
        }
        base = multiply(base, base);
        power >>= 1;
    }
    result
}

/// Restore missing data bytes. Bit i in `missing` marks shard i as absent.
/// Every shard must have the same length. Absent parity need never be rebuilt.
pub fn recover(shards: &mut [&mut [u8]; TOTAL_SHARDS], missing: u8) -> bool {
    if missing >= (1 << TOTAL_SHARDS) || missing.count_ones() > 2 {
        return false;
    }
    let length = shards[0].len();
    if length == 0 || shards.iter().any(|shard| shard.len() != length) {
        return false;
    }
    let available = |index: usize| missing & (1 << index) == 0;
    let mut missing_data = (0..DATA_SHARDS).filter(|&index| !available(index));
    let Some(first) = missing_data.next() else {
        return true;
    };
    let mut parity = (0..COEFFICIENTS.len()).filter(|&row| available(DATA_SHARDS + row));
    let Some(row) = parity.next() else {
        return false;
    };

    let residual = |row: usize, offset: usize, shards: &[&mut [u8]; TOTAL_SHARDS]| {
        let mut value = shards[DATA_SHARDS + row][offset];
        for column in (0..DATA_SHARDS).filter(|&column| available(column)) {
            value ^= multiply(COEFFICIENTS[row][column], shards[column][offset]);
        }
        value
    };

    if let Some(second) = missing_data.next() {
        let Some(other_row) = parity.next() else {
            return false;
        };
        // In characteristic two, subtracting and adding are both XOR.
        let [a, b] = [COEFFICIENTS[row][first], COEFFICIENTS[row][second]];
        let [c, d] = [
            COEFFICIENTS[other_row][first],
            COEFFICIENTS[other_row][second],
        ];
        let det = multiply(a, d) ^ multiply(b, c);
        if det == 0 {
            return false;
        }
        let inv = inverse(det);
        let [a, b, c, d] = [d, b, c, a].map(|coefficient| multiply(coefficient, inv));
        for offset in 0..length {
            let x = residual(row, offset, shards);
            let y = residual(other_row, offset, shards);
            shards[first][offset] = multiply(a, x) ^ multiply(b, y);
            shards[second][offset] = multiply(c, x) ^ multiply(d, y);
        }
    } else {
        let inv = inverse(COEFFICIENTS[row][first]);
        for offset in 0..length {
            shards[first][offset] = multiply(inv, residual(row, offset, shards));
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovers_all_valid_loss_patterns_preserving_the_data() {
        let mut expected = [[0u8; 142]; TOTAL_SHARDS];
        for (column, packet) in expected.iter_mut().take(DATA_SHARDS).enumerate() {
            for (offset, byte) in packet.iter_mut().enumerate() {
                *byte = (167 * offset + 43 * column + offset * column) as u8;
            }
        }
        for (row, coefficients) in COEFFICIENTS.iter().enumerate() {
            for offset in 0..expected[0].len() {
                expected[DATA_SHARDS + row][offset] =
                    coefficients
                        .iter()
                        .enumerate()
                        .fold(0, |value, (column, &coefficient)| {
                            value ^ multiply(expected[column][offset], coefficient)
                        });
            }
        }
        for missing in 0..(1u8 << TOTAL_SHARDS) {
            let mut input = expected;
            for (index, shard) in input.iter_mut().enumerate() {
                if missing & (1 << index) != 0 {
                    shard.fill(0xee);
                }
            }
            let before = input;
            let mut shards = input.each_mut().map(|shard| shard.as_mut_slice());
            if missing.count_ones() <= 2 {
                assert!(recover(&mut shards, missing), "mask {missing:#08b}");
                assert_eq!(input[..DATA_SHARDS], expected[..DATA_SHARDS]);
                assert_eq!(input[DATA_SHARDS..], before[DATA_SHARDS..]);
            } else {
                assert!(!recover(&mut shards, missing));
                assert_eq!(input, before);
            }
        }
    }
}
