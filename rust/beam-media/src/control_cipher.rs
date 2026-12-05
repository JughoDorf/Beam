use super::control_v2::{self, HEADER, INNER_HEADER, PREFIX};
use openssl::{cipher::Cipher as OpenSslCipher, cipher_ctx::CipherCtx};
use ring::aead::{AES_128_GCM, LessSafeKey, UnboundKey};
use std::{ptr, slice};

const LEGACY_MAX_PLAINTEXT: usize = 256;

enum Mode {
    V2(LessSafeKey),
    Legacy(CipherCtx),
}

pub(super) struct Cipher {
    mode: Mode,
    sequence: u32,
}

fn legacy_context(key: &[u8; 16]) -> Option<CipherCtx> {
    let mut context = CipherCtx::new().ok()?;
    context
        .encrypt_init(Some(OpenSslCipher::aes_128_gcm()), None, None)
        .ok()?;
    context.set_iv_length(16).ok()?;
    context.encrypt_init(None, Some(key), None).ok()?;
    Some(context)
}

#[unsafe(no_mangle)]
extern "C" fn beam_client_control_new(key: &[u8; 16], control_v2: bool) -> *mut Cipher {
    let mode = if control_v2 {
        UnboundKey::new(&AES_128_GCM, key)
            .ok()
            .map(|key| Mode::V2(LessSafeKey::new(key)))
    } else {
        legacy_context(key).map(Mode::Legacy)
    };
    mode.map_or(ptr::null_mut(), |mode| {
        Box::into_raw(Box::new(Cipher { mode, sequence: 0 }))
    })
}

/// All senders have stopped using this cipher.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_client_control_free(cipher: *mut Cipher) {
    if !cipher.is_null() {
        drop(unsafe { Box::from_raw(cipher) });
    }
}

impl Cipher {
    /// ENet's send lock serializes access. Output is disjoint from payload and
    /// writable for exactly `capacity` bytes, which may be uninitialized.
    pub(super) unsafe fn seal(
        &mut self,
        message_type: u16,
        payload: &[u8],
        output: *mut u8,
        capacity: usize,
    ) -> bool {
        let Some(count) = (PREFIX + INNER_HEADER).checked_add(payload.len()) else {
            return false;
        };
        if count > u16::MAX as usize + 4 || capacity != count || output.is_null() {
            return false;
        }
        let plaintext_len = count - PREFIX;
        let seq = self.sequence;
        match &mut self.mode {
            Mode::V2(key) => {
                let Some(next) = seq.checked_add(1) else {
                    return false;
                };
                self.sequence = next;
                unsafe {
                    ptr::write_bytes(output, 0, PREFIX + INNER_HEADER);
                    ptr::copy_nonoverlapping(
                        payload.as_ptr(),
                        output.add(PREFIX + INNER_HEADER),
                        payload.len(),
                    );
                }
                let packet = unsafe { slice::from_raw_parts_mut(output, count) };
                write_message_header(&mut packet[PREFIX..], message_type, payload.len());
                control_v2::seal(key, seq, b'C', packet).is_some()
            }
            Mode::Legacy(context) => {
                if plaintext_len > LEGACY_MAX_PLAINTEXT {
                    return false;
                }
                self.sequence = seq.wrapping_add(1);
                let mut plaintext = [0; LEGACY_MAX_PLAINTEXT];
                write_message_header(&mut plaintext, message_type, payload.len());
                plaintext[INNER_HEADER..plaintext_len].copy_from_slice(payload);
                unsafe { ptr::write_bytes(output, 0, count) };
                let packet = unsafe { slice::from_raw_parts_mut(output, count) };
                seal_legacy(context, seq, &plaintext[..plaintext_len], packet).is_some()
            }
        }
    }
}

fn write_message_header(plaintext: &mut [u8], message_type: u16, payload_len: usize) {
    plaintext[..2].copy_from_slice(&message_type.to_le_bytes());
    plaintext[2..INNER_HEADER].copy_from_slice(&(payload_len as u16).to_le_bytes());
}

fn seal_legacy(
    context: &mut CipherCtx,
    seq: u32,
    plaintext: &[u8],
    packet: &mut [u8],
) -> Option<()> {
    let mut iv = [0; 16];
    iv[0] = seq as u8; // This is the IV layout used by classic GameStream.
    let length = (packet.len() - 4) as u16;
    let (prefix, ciphertext) = packet.split_at_mut(PREFIX);
    prefix[..2].copy_from_slice(&1_u16.to_le_bytes());
    prefix[2..4].copy_from_slice(&length.to_le_bytes());
    prefix[4..HEADER].copy_from_slice(&seq.to_le_bytes());
    context.encrypt_init(None, None, Some(&iv)).ok()?;
    let written = context.cipher_update(plaintext, Some(ciphertext)).ok()?;
    let final_bytes = context.cipher_final(&mut ciphertext[written..]).ok()?;
    if written + final_bytes != ciphertext.len() {
        return None;
    }
    context.tag(&mut prefix[HEADER..]).ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use openssl::symm::{Cipher as SymmetricCipher, encrypt_aead};

    fn new_cipher(key: &[u8; 16], modern: bool) -> Box<Cipher> {
        let cipher = beam_client_control_new(key, modern);
        assert!(!cipher.is_null());
        unsafe { Box::from_raw(cipher) }
    }

    #[test]
    fn control_v2_remains_directional_and_rejects_sequence_wrap() {
        let mut cipher = new_cipher(&[8; 16], true);
        let mut wire = [0; PREFIX + INNER_HEADER + 2];
        let mut decoded = [0; 32];
        assert!(unsafe { cipher.seal(0x0412, &[1, 100], wire.as_mut_ptr(), wire.len()) });
        assert_eq!(&wire[..8], &[1, 0, 26, 0, 0, 0, 0, 0]);
        let Mode::V2(key) = &cipher.mode else {
            panic!("expected V2")
        };
        assert_eq!(
            control_v2::open_after_type(key, b'C', &wire[2..], &mut decoded),
            Some(6)
        );
        assert_eq!(&decoded[..6], &[0x12, 4, 2, 0, 1, 100]);
        assert_eq!(
            control_v2::open_after_type(key, b'H', &wire[2..], &mut decoded),
            None
        );
        cipher.sequence = u32::MAX;
        assert!(!unsafe { cipher.seal(0x0412, &[1, 100], wire.as_mut_ptr(), wire.len()) });
    }

    #[test]
    fn legacy_control_matches_the_tag_first_wire_layout_and_size_limit() {
        let key = [42; 16];
        let mut cipher = new_cipher(&key, false);
        cipher.sequence = 255;
        for (sequence, payload) in [(255_u32, &[][..]), (256, &[0x69; 252][..])] {
            let mut wire = vec![0; PREFIX + INNER_HEADER + payload.len()];
            assert!(unsafe { cipher.seal(0x0606, payload, wire.as_mut_ptr(), wire.len()) });
            let mut plaintext = vec![6, 6, payload.len() as u8, 0];
            plaintext.extend_from_slice(payload);
            let mut iv = [0; 16];
            iv[0] = sequence as u8;
            let mut tag = [0; 16];
            let ciphertext = encrypt_aead(
                SymmetricCipher::aes_128_gcm(),
                &key,
                Some(&iv),
                &[],
                &plaintext,
                &mut tag,
            )
            .unwrap();
            assert_eq!(&wire[..2], &1_u16.to_le_bytes());
            assert_eq!(&wire[2..4], &((wire.len() - 4) as u16).to_le_bytes());
            assert_eq!(&wire[4..HEADER], &sequence.to_le_bytes());
            assert_eq!(&wire[HEADER..PREFIX], &tag);
            assert_eq!(&wire[PREFIX..], &ciphertext);
        }
        let mut wire = [0; PREFIX + INNER_HEADER + 253];
        assert!(!unsafe { cipher.seal(0x0606, &[1; 253], wire.as_mut_ptr(), wire.len()) });
        assert_eq!(cipher.sequence, 257);
    }
}
