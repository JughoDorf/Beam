use ring::aead::{AES_128_GCM, Aad, LessSafeKey, Nonce, UnboundKey};
use std::{ptr, slice};

const MAX_BATCH: usize = 64;

#[repr(C)]
pub struct VideoPrefix {
    nonce: [u8; 12],
    frame: [u8; 4],
    tag: [u8; 16],
}

pub struct VideoCipher {
    key: LessSafeKey,
    next_nonce: u64,
}

/// # Safety
/// `key` must point to `length` initialized bytes when `length` is 16.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_video_cipher_create(
    key: *const u8,
    length: usize,
) -> *mut VideoCipher {
    if length != AES_128_GCM.key_len() || key.is_null() {
        return ptr::null_mut();
    }
    let bytes = unsafe { slice::from_raw_parts(key, length) };
    let Ok(key) = UnboundKey::new(&AES_128_GCM, bytes) else {
        return ptr::null_mut();
    };
    Box::into_raw(Box::new(VideoCipher {
        key: LessSafeKey::new(key),
        next_nonce: 0,
    }))
}

/// # Safety
/// `cipher` must be an unconsumed handle from `beam_video_cipher_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_video_cipher_free(cipher: *mut VideoCipher) {
    drop(unsafe { Box::from_raw(cipher) });
}

/// # Safety
/// The caller must exclusively own the live cipher, the packet data and the
/// output prefixes for this call. For a valid batch, `packets` must hold `count`
/// pointers to disjoint initialized `packet_size` byte buffers and `prefixes`
/// must hold writable storage for `count` prefixes. The caller discards the
/// entire batch if sealing fails.
pub(crate) unsafe fn encrypt_batch(
    cipher: &mut VideoCipher,
    packets: *const *mut u8,
    count: usize,
    packet_size: usize,
    prefixes: *mut VideoPrefix,
    frame: u32,
) -> bool {
    if !(1..=MAX_BATCH).contains(&count)
        || !(1..=u16::MAX as usize).contains(&packet_size)
        || packets.is_null()
        || prefixes.is_null()
    {
        return false;
    }
    let packets = unsafe { slice::from_raw_parts(packets, count) };
    if packets.iter().any(|packet| packet.is_null()) {
        return false;
    }
    let first = cipher.next_nonce;
    let Some(next) = first.checked_add(count as u64) else {
        return false;
    };
    // Retire all nonces even if the caller discards the batch after an error.
    // Each launch supplies its own key. The domain byte matches the legacy
    // video stream and keeps these nonces distinct from control and RTSP.
    cipher.next_nonce = next;
    for (index, &packet) in packets.iter().enumerate() {
        let mut nonce = [0; 12];
        nonce[..8].copy_from_slice(&(first + index as u64).to_le_bytes());
        nonce[11] = b'V';
        let data = unsafe { slice::from_raw_parts_mut(packet, packet_size) };
        let Ok(tag) = cipher.key.seal_in_place_separate_tag(
            Nonce::assume_unique_for_key(nonce),
            Aad::empty(),
            data,
        ) else {
            return false;
        };
        let mut prefix = VideoPrefix {
            nonce,
            frame: frame.to_le_bytes(),
            tag: [0; 16],
        };
        prefix.tag.copy_from_slice(tag.as_ref());
        unsafe { prefixes.add(index).write(prefix) };
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::MaybeUninit;

    const KEY: [u8; 16] = [0xa5; 16];

    fn cipher() -> Box<VideoCipher> {
        let cipher = unsafe { beam_video_cipher_create(KEY.as_ptr(), KEY.len()) };
        assert!(!cipher.is_null());
        unsafe { Box::from_raw(cipher) }
    }

    #[test]
    fn prefixes_preserve_the_wire_layout_and_counters_across_batches() {
        assert_eq!(size_of::<VideoPrefix>(), 32);
        let mut cipher = cipher();
        let mut counter = 0u64;
        for frame in [0x00ff_ffffu32, 0x0100_0000] {
            let mut data = [[0x42; 1313], [0x9d; 1313]];
            let packets = data.each_mut().map(|packet| packet.as_mut_ptr());
            let mut prefixes = [const { MaybeUninit::<VideoPrefix>::uninit() }; 2];
            assert!(unsafe {
                encrypt_batch(
                    &mut cipher,
                    packets.as_ptr(),
                    2,
                    1313,
                    prefixes.as_mut_ptr().cast(),
                    frame,
                )
            });
            for (index, prefix) in prefixes.into_iter().enumerate() {
                let prefix = unsafe { prefix.assume_init() };
                assert_eq!(&prefix.nonce[..8], &counter.to_le_bytes());
                assert_eq!(&prefix.nonce[8..], &[0, 0, 0, b'V']);
                assert_eq!(prefix.frame, frame.to_le_bytes());
                counter += 1;
                let mut sealed = data[index].to_vec();
                sealed.extend_from_slice(&prefix.tag);
                let plain = cipher
                    .key
                    .open_in_place(
                        Nonce::assume_unique_for_key(prefix.nonce),
                        Aad::empty(),
                        &mut sealed,
                    )
                    .unwrap();
                assert_eq!(plain, &[if index == 0 { 0x42 } else { 0x9d }; 1313]);
            }
        }
    }

    #[test]
    fn rejects_invalid_keys_and_batches_before_encryption() {
        assert!(unsafe { beam_video_cipher_create(KEY.as_ptr(), KEY.len() - 1) }.is_null());
        let mut cipher = cipher();
        let mut data = [0xa5; 32];
        let packets = [data.as_mut_ptr(), ptr::null_mut()];
        let mut prefixes = [const { MaybeUninit::<VideoPrefix>::uninit() }; 2];
        assert!(!unsafe {
            encrypt_batch(
                &mut cipher,
                packets.as_ptr(),
                2,
                data.len(),
                prefixes.as_mut_ptr().cast(),
                0,
            )
        });
        assert_eq!(cipher.next_nonce, 0);
        cipher.next_nonce = u64::MAX;
        assert!(!unsafe {
            encrypt_batch(
                &mut cipher,
                packets.as_ptr(),
                1,
                data.len(),
                prefixes.as_mut_ptr().cast(),
                0,
            )
        });
        assert_eq!(data, [0xa5; 32]);
    }
}
