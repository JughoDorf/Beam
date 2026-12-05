use super::control_v2::{self, INNER_HEADER, PREFIX};
use ring::aead::{AES_128_GCM, LessSafeKey, UnboundKey};
use std::{ptr, slice};

pub struct ControlCipher {
    key: LessSafeKey,
    next_sequence: u32,
}

impl ControlCipher {
    pub(super) fn new(key: &[u8]) -> Option<Self> {
        let key = UnboundKey::new(&AES_128_GCM, key).ok()?;
        Some(Self {
            key: LessSafeKey::new(key),
            next_sequence: 0,
        })
    }

    fn seal(&mut self, data: &[u8], packet: &mut [u8]) -> Option<usize> {
        let count = PREFIX + data.len();
        if data.len() < INNER_HEADER || packet.len() < count {
            return None;
        }
        let sequence = self.next_sequence;
        self.next_sequence = sequence.checked_add(1)?;
        packet[PREFIX..count].copy_from_slice(data);
        control_v2::seal(&self.key, sequence, b'H', &mut packet[..count])?;
        Some(count)
    }

    // The C++ dispatcher has consumed the two-byte outer type.
    pub(super) fn open(&self, packet: &[u8], output: &mut [u8]) -> Option<usize> {
        control_v2::open_after_type(&self.key, b'C', packet, output)
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_cipher_create(
    key: *const u8,
    length: usize,
) -> *mut ControlCipher {
    if key.is_null() || length != AES_128_GCM.key_len() {
        return ptr::null_mut();
    }
    ControlCipher::new(unsafe { slice::from_raw_parts(key, length) })
        .map_or(ptr::null_mut(), |cipher| Box::into_raw(Box::new(cipher)))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_cipher_free(cipher: *mut ControlCipher) {
    if !cipher.is_null() {
        drop(unsafe { Box::from_raw(cipher) });
    }
}

// FFI callers provide disjoint, valid buffers and a live, exclusively owned cipher.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_seal(
    cipher: &mut ControlCipher,
    input: *const u8,
    length: usize,
    output: *mut u8,
    capacity: usize,
) -> usize {
    if input.is_null() || output.is_null() || length > u16::MAX as usize {
        return 0;
    }
    cipher
        .seal(unsafe { slice::from_raw_parts(input, length) }, unsafe {
            slice::from_raw_parts_mut(output, capacity)
        })
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::control_v2::HEADER;
    use ring::aead::{Aad, Nonce};

    fn key() -> LessSafeKey {
        LessSafeKey::new(UnboundKey::new(&AES_128_GCM, &[7; 16]).unwrap())
    }

    #[test]
    fn preserves_header_tag_and_direction_on_the_wire() {
        let mut cipher = ControlCipher {
            key: key(),
            next_sequence: 0x0102_0304,
        };
        let mut packet = [0; 40];
        let data = [0x17, 0x01, 2, 0, 0xaa, 0xbb];
        let count = cipher.seal(&data, &mut packet).unwrap();
        assert_eq!(&packet[..HEADER], &[1, 0, 26, 0, 4, 3, 2, 1]);
        let mut verify = packet[PREFIX..count].to_vec();
        verify.extend_from_slice(&packet[HEADER..PREFIX]);
        let iv = Nonce::assume_unique_for_key([4, 3, 2, 1, 0, 0, 0, 0, 0, 0, b'H', b'C']);
        assert_eq!(
            key().open_in_place(iv, Aad::empty(), &mut verify).unwrap(),
            data
        );
        assert!(cipher.open(&packet[2..count], &mut [0; 32]).is_none());
        cipher.next_sequence = u32::MAX;
        assert!(cipher.seal(&data, &mut packet).is_none());
    }

    #[test]
    fn accepts_client_packets_and_rejects_truncation_and_invalid_tags() {
        let cipher = ControlCipher {
            key: key(),
            next_sequence: 0,
        };
        let data = [1, 2, 1, 0, 3];
        let mut packet = [0; PREFIX + 5];
        packet[PREFIX..].copy_from_slice(&data);
        control_v2::seal(&key(), 9, b'C', &mut packet).unwrap();
        let packet = &mut packet[2..];
        let mut output = [0; 32];
        assert_eq!(cipher.open(&packet, &mut output), Some(5));
        assert_eq!(&output[..5], &[1, 2, 1, 0, 3]);
        assert!(
            cipher
                .open(&packet[..packet.len() - 1], &mut output)
                .is_none()
        );
        packet[6] ^= 1;
        assert!(cipher.open(&packet, &mut output).is_none());
    }
}
