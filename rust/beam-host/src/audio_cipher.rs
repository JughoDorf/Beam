use aes::Aes128Enc;
use cbc::cipher::{BlockModeEncrypt, InnerIvInit, KeyInit, block_padding::Pkcs7};

const AES_BLOCK: usize = 16;

pub struct AudioCipher {
    key: Aes128Enc,
    key_id: u32,
}

impl AudioCipher {
    pub fn new(key: &[u8; AES_BLOCK], key_id: u32) -> Self {
        Self {
            key: Aes128Enc::new(key.into()),
            key_id,
        }
    }

    pub fn encrypt(&self, sequence: u16, input: &[u8], output: &mut [u8]) -> Option<usize> {
        let mut iv = [0; AES_BLOCK];
        // GameStream uses the launch key ID and the 16-bit wire sequence.
        iv[..4].copy_from_slice(&self.key_id.wrapping_add(u32::from(sequence)).to_be_bytes());
        cbc::Encryptor::inner_iv_init(&self.key, &iv.into())
            .encrypt_padded_b2b::<Pkcs7>(input, output)
            .ok()
            .map(<[u8]>::len)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encrypts_cbc_with_wire_iv_and_full_padding_block() {
        let key = [0u8; AES_BLOCK];
        let cipher = AudioCipher::new(&key, u32::MAX - 1);
        let mut input = [0; AES_BLOCK];
        input[3] = 1;
        let mut output = [0; 2 * AES_BLOCK];
        assert_eq!(cipher.encrypt(3, &input, &mut output), Some(32));
        // The first plaintext block equals the IV, so CBC's first input is zero.
        assert_eq!(
            output[..16],
            [
                0x66, 0xe9, 0x4b, 0xd4, 0xef, 0x8a, 0x2c, 0x3b, 0x88, 0x4c, 0xfa, 0x59, 0xca, 0x34,
                0x2b, 0x2e
            ]
        );
        assert_eq!(cipher.encrypt(3, &input, &mut output[..31]), None);
    }
}
