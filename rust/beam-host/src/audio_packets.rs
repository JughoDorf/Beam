use std::slice;

use crate::{audio_cipher::AudioCipher, fec::encode_audio};

const DATA_SHARDS: usize = 4;
const PARITY_SHARDS: usize = 2;
const CAPACITY: usize = 2048;
const RTP_HEADER: usize = 12;
const FEC_HEADER: usize = 24;

pub struct Packetizer {
    cipher: Option<AudioCipher>,
    sequence: u16,
    timestamp: u32,
    packet_duration: u32,
    block_timestamp: u32,
    block_length: Option<usize>,
    shards: [[u8; CAPACITY]; DATA_SHARDS + PARITY_SHARDS],
}

impl Packetizer {
    fn new(cipher: Option<AudioCipher>, packet_duration: u32) -> Self {
        Self {
            cipher,
            sequence: 0,
            timestamp: 0,
            packet_duration,
            block_timestamp: 0,
            block_length: None,
            shards: [[0; CAPACITY]; DATA_SHARDS + PARITY_SHARDS],
        }
    }

    fn send(&mut self, packet: &[u8], mut emit: impl FnMut(&[u8], &[u8])) -> Option<()> {
        let sequence = self.sequence;
        let timestamp = self.timestamp;
        let index = usize::from(sequence) % DATA_SHARDS;
        let shard = &mut self.shards[index];
        let length = match &self.cipher {
            Some(cipher) => cipher.encrypt(sequence, packet, shard)?,
            None => {
                shard.get_mut(..packet.len())?.copy_from_slice(packet);
                packet.len()
            }
        };
        self.sequence = sequence.wrapping_add(1);
        self.timestamp = timestamp.wrapping_add(self.packet_duration);

        if index == 0 {
            self.block_timestamp = timestamp;
            self.block_length = Some(length);
        } else if self.block_length != Some(length) {
            // The receiver requires equal-length shards within a block.
            self.block_length = None;
        }

        emit(&rtp_header(97, sequence, timestamp), &shard[..length]);
        if index == DATA_SHARDS - 1 && self.block_length == Some(length) {
            encode_audio(&mut self.shards, length);
            let mut header = [0; FEC_HEADER];
            header[13] = 97;
            header[14..16].copy_from_slice(&(sequence - index as u16).to_be_bytes());
            header[16..20].copy_from_slice(&self.block_timestamp.to_be_bytes());
            for parity in 0..PARITY_SHARDS {
                let sequence = sequence.wrapping_add(parity as u16 + 1);
                header[..RTP_HEADER].copy_from_slice(&rtp_header(127, sequence, 0));
                header[RTP_HEADER] = parity as u8;
                emit(&header, &self.shards[DATA_SHARDS + parity][..length]);
            }
        }
        Some(())
    }
}

fn rtp_header(kind: u8, sequence: u16, timestamp: u32) -> [u8; RTP_HEADER] {
    let mut header = [0; RTP_HEADER];
    header[..2].copy_from_slice(&[0x80, kind]);
    header[2..4].copy_from_slice(&sequence.to_be_bytes());
    header[4..8].copy_from_slice(&timestamp.to_be_bytes());
    header
}

/// For encrypted sessions `key` points to a live 16-byte key. A null key
/// selects the legacy unencrypted audio format.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_packets_create(
    key: *const [u8; 16],
    key_id: u32,
    packet_duration: u32,
) -> *mut Packetizer {
    let cipher = unsafe { key.as_ref() }.map(|key| AudioCipher::new(key, key_id));
    Box::into_raw(Box::new(Packetizer::new(cipher, packet_duration)))
}

/// The pointer must be an unconsumed packetizer from `beam_audio_packets_create`.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_packets_free(state: *mut Packetizer) {
    drop(unsafe { Box::from_raw(state) });
}

type Emit = unsafe extern "C" fn(*mut std::ffi::c_void, *const u8, usize, *const u8, usize);

/// Input must contain `length` initialized bytes. The synchronous callback
/// must return without retaining pointers, throwing, or reentering the packetizer.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_packetize(
    state: &mut Packetizer,
    data: *const u8,
    length: usize,
    emit: Emit,
    context: *mut std::ffi::c_void,
) -> bool {
    if data.is_null() || !(1..=CAPACITY).contains(&length) {
        return false;
    }
    let packet = unsafe { slice::from_raw_parts(data, length) };
    state
        .send(packet, |header, payload| unsafe {
            emit(
                context,
                header.as_ptr(),
                header.len(),
                payload.as_ptr(),
                payload.len(),
            );
        })
        .is_some()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retains_rtp_fec_headers_and_counter_wrap() {
        let mut state = Packetizer::new(None, 5);
        state.sequence = 65532;
        state.timestamp = u32::MAX - 14;
        let mut packets = Vec::new();
        for index in 0..5 {
            state
                .send(&[index; 16], |header, body| {
                    packets.push((header.to_vec(), body.to_vec()))
                })
                .unwrap();
        }
        assert_eq!(packets.len(), 7);
        assert_eq!(
            packets[0].0,
            [0x80, 97, 0xff, 0xfc, 0xff, 0xff, 0xff, 0xf1, 0, 0, 0, 0]
        );
        assert_eq!(
            packets[4].0,
            [
                0x80, 127, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 97, 0xff, 0xfc, 0xff, 0xff, 0xff, 0xf1,
                0, 0, 0, 0
            ]
        );
        assert_eq!(&packets[5].0[2..4], &[0, 1]);
        assert_eq!(packets[5].0[12], 1);
        assert_eq!(&packets[6].0[2..8], &[0, 0, 0, 0, 0, 5]);
        assert_eq!(packets[6].1, [4; 16]);
    }

    #[test]
    fn resumes_parity_after_a_block_with_mismatched_lengths() {
        let mut state = Packetizer::new(None, 5);
        let mut parity = 0;
        for length in [16, 8, 16, 16, 16, 16, 16, 16] {
            state
                .send(&[0; 16][..length], |header, _| {
                    parity += usize::from(header[1] == 127)
                })
                .unwrap();
        }
        assert_eq!(parity, 2);
    }
}
