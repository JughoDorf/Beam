use aes::Aes128Dec;
use cbc::cipher::{BlockModeDecrypt, InnerIvInit, KeyInit, block_padding::Pkcs7};
use ring::aead::{AES_128_GCM, Aad, LessSafeKey, Nonce, Tag, UnboundKey};
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};

const AUDIO_BLOCK: usize = 16;
pub(super) const VIDEO_PREFIX: usize = 32;
const RTP_HEADER: usize = 12;

pub(super) struct AudioReceiver {
    key: Aes128Dec,
    key_id: u32,
}

impl AudioReceiver {
    pub(super) fn new(key: &[u8; AUDIO_BLOCK], key_id: u32) -> Self {
        Self {
            key: Aes128Dec::new(key.into()),
            key_id,
        }
    }

    pub(super) fn open(&self, sequence: u16, ciphertext: &mut [u8]) -> Option<usize> {
        let length = if !ciphertext.is_empty() && ciphertext.len().is_multiple_of(AUDIO_BLOCK) {
            self.decrypt(sequence, ciphertext)
        } else {
            None
        };
        AUDIO.record(length.is_some());
        length
    }

    fn decrypt(&self, sequence: u16, ciphertext: &mut [u8]) -> Option<usize> {
        // GameStream adds the 16-bit RTP sequence to the 32-bit launch key ID.
        let mut iv = [0; AUDIO_BLOCK];
        iv[..4].copy_from_slice(&self.key_id.wrapping_add(u32::from(sequence)).to_be_bytes());
        let opus = cbc::Decryptor::inner_iv_init(&self.key, &iv.into())
            .decrypt_padded::<Pkcs7>(ciphertext)
            .ok()?;
        (!opus.is_empty()).then_some(opus.len())
    }
}

pub(super) struct VideoReceiver(LessSafeKey);

impl VideoReceiver {
    pub(super) fn new(key: &[u8; 16]) -> Option<Self> {
        Some(Self(LessSafeKey::new(
            UnboundKey::new(&AES_128_GCM, key).ok()?,
        )))
    }

    pub(super) fn open(&self, datagram: &mut [u8]) -> bool {
        let result = if datagram.len() >= VIDEO_PREFIX + RTP_HEADER {
            let (prefix, payload) = datagram.split_at_mut(VIDEO_PREFIX);
            self.decrypt((&*prefix).try_into().expect("fixed video prefix"), payload)
        } else {
            None
        };
        VIDEO.record(result.is_some());
        result.is_some()
    }

    fn decrypt(&self, prefix: &[u8; VIDEO_PREFIX], ciphertext: &mut [u8]) -> Option<usize> {
        let nonce = Nonce::try_assume_unique_for_key(&prefix[..12]).ok()?;
        // Bytes 12..16 are a frame-number hint used only by the RTP queue.
        let tag = Tag::try_from(&prefix[16..]).ok()?;
        self.0
            .open_in_place_separate_tag(nonce, Aad::empty(), tag, ciphertext, 0..)
            .ok()
            .map(|plaintext| plaintext.len())
    }
}

#[derive(Clone, Copy, Default)]
pub struct PacketCryptoStats {
    pub opened: u64,
    pub rejected: u64,
}

#[derive(Clone, Copy, Default)]
pub struct MediaCryptoStats {
    pub audio: PacketCryptoStats,
    pub video: PacketCryptoStats,
}

struct Counters {
    opened: AtomicU64,
    rejected: AtomicU64,
}

impl Counters {
    const fn new() -> Self {
        Self {
            opened: AtomicU64::new(0),
            rejected: AtomicU64::new(0),
        }
    }

    fn clear(&self) {
        self.opened.store(0, Relaxed);
        self.rejected.store(0, Relaxed);
    }

    fn record(&self, opened: bool) {
        if opened {
            self.opened.fetch_add(1, Relaxed);
        } else {
            self.rejected.fetch_add(1, Relaxed);
        }
    }

    fn stats(&self) -> PacketCryptoStats {
        PacketCryptoStats {
            opened: self.opened.load(Relaxed),
            rejected: self.rejected.load(Relaxed),
        }
    }
}

static AUDIO: Counters = Counters::new();
static VIDEO: Counters = Counters::new();

pub(super) fn reset() {
    AUDIO.clear();
    VIDEO.clear();
}

pub(super) fn stats() -> MediaCryptoStats {
    MediaCryptoStats {
        audio: AUDIO.stats(),
        video: VIDEO.stats(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use aes::Aes128Enc;
    use cbc::cipher::{BlockModeEncrypt, KeyIvInit};

    #[test]
    fn audio_unwraps_sequence_and_checks_padding_and_block_size() {
        let key = [0xa1; AUDIO_BLOCK];
        let receiver = AudioReceiver::new(&key, u32::MAX - 1);
        let mut iv = [0; AUDIO_BLOCK];
        iv[..4].copy_from_slice(&1_u32.to_be_bytes());
        let payload = [0xbd; AUDIO_BLOCK];
        let mut ciphertext = [0; 2 * AUDIO_BLOCK];
        cbc::Encryptor::<Aes128Enc>::new((&key).into(), (&iv).into())
            .encrypt_padded_b2b::<Pkcs7>(&payload, &mut ciphertext)
            .unwrap();
        let mut output = ciphertext;
        assert_eq!(receiver.open(3, &mut output), Some(payload.len()));
        assert_eq!(&output[..payload.len()], &payload);
        assert_eq!(receiver.open(3, &mut ciphertext[..31]), None);
        // In CBC, the final byte of the first ciphertext block masks the
        // final padding byte of the second. This changes 0x10 to 0x00.
        ciphertext[AUDIO_BLOCK - 1] ^= 0x10;
        assert_eq!(receiver.open(3, &mut ciphertext), None);
    }

    #[test]
    fn video_matches_wire_prefix_and_rejects_invalid_packets() {
        let key = [0x13; 16];
        let receiver = VideoReceiver(LessSafeKey::new(
            UnboundKey::new(&AES_128_GCM, &key).unwrap(),
        ));
        let mut nonce = [0; 12];
        nonce[..8].copy_from_slice(&42_u64.to_le_bytes());
        nonce[11] = b'V';
        let payload = [0x78; RTP_HEADER + 35];
        let mut datagram = [0; VIDEO_PREFIX + RTP_HEADER + 35];
        datagram[..12].copy_from_slice(&nonce);
        datagram[12..16].copy_from_slice(&7_u32.to_le_bytes());
        datagram[VIDEO_PREFIX..].copy_from_slice(&payload);
        let tag = receiver
            .0
            .seal_in_place_separate_tag(
                Nonce::assume_unique_for_key(nonce),
                Aad::empty(),
                &mut datagram[VIDEO_PREFIX..],
            )
            .unwrap();
        datagram[16..VIDEO_PREFIX].copy_from_slice(tag.as_ref());
        let mut opened = datagram;
        assert!(receiver.open(&mut opened));
        assert_eq!(opened[VIDEO_PREFIX..], payload);
        assert_eq!(opened[..VIDEO_PREFIX], datagram[..VIDEO_PREFIX]);
        assert!(!receiver.open(&mut opened[..VIDEO_PREFIX]));
        opened = datagram;
        opened[VIDEO_PREFIX + 10] ^= 1;
        assert!(!receiver.open(&mut opened));
        datagram[16] ^= 1;
        assert!(!receiver.open(&mut datagram));
    }
}
