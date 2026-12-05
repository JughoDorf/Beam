use crate::{fec, video_cipher::VideoPrefix};
use beam_netcore::video_fec::MAX_SHARDS;
use std::ptr;

const HEADER: usize = 32;
const PICTURE: u8 = 1;
const END: u8 = 2;
const START: u8 = 4;
const FRAME_HEADER: usize = 8;
const MAX_BLOCKS: usize = 4;
const MAX_DATA_WITHOUT_FEC: usize = (1 << 10) - 1;
const PREFIX: usize = size_of::<VideoPrefix>();

pub(crate) struct FrameInfo {
    pub(crate) bytes: usize,
    pub(crate) blocks: usize,
    pub(crate) requested_blocks: usize,
}

pub(crate) struct BlockInfo {
    pub(crate) data: *mut u8,
    pub(crate) data_bytes: usize,
    pub(crate) parity: *mut u8,
    pub(crate) parity_bytes: usize,
    pub(crate) packets: *const *mut u8,
    pub(crate) count: usize,
    pub(crate) prefixes: *mut u8,
    pub(crate) percentage: usize,
}

struct FrameLayout {
    stride: usize,
    data_shards: usize,
    shards_per_block: usize,
    blocks: usize,
    percentage: usize,
    min_parity: usize,
    encrypted: bool,
}

impl FrameLayout {
    fn block_sizes(&self, index: usize) -> Option<(usize, usize, fec::VideoLayout)> {
        let first = index * self.shards_per_block;
        let data = self
            .data_shards
            .checked_sub(first)?
            .min(self.shards_per_block);
        Some((
            first,
            data,
            fec::video_layout(data, self.percentage, self.min_parity)?,
        ))
    }
}

#[derive(Default)]
pub(crate) struct VideoBuffer {
    frame: Vec<u8>,
    parity: Vec<u8>,
    prefixes: Vec<u8>,
    packets: Vec<*mut u8>,
    layout: Option<FrameLayout>,
}

fn grow(buffer: &mut Vec<u8>, size: usize) -> Option<&mut [u8]> {
    if size > buffer.len() {
        buffer.try_reserve(size - buffer.len()).ok()?;
        buffer.resize(size, 0);
    }
    Some(&mut buffer[..size])
}

impl VideoBuffer {
    pub(crate) fn packet_count(&self) -> Option<usize> {
        let layout = self.layout.as_ref()?;
        (0..layout.blocks).try_fold(0, |count, index| {
            let (_, data, fec) = layout.block_sizes(index)?;
            Some(count + data + fec.parity)
        })
    }

    pub(crate) fn pack(
        &mut self,
        payload: &[u8],
        stride: usize,
        frame_type: u8,
        latency: u16,
        percentage: usize,
        min_parity: usize,
        encrypted: bool,
    ) -> Option<FrameInfo> {
        self.layout = None;
        if stride > u16::MAX as usize || percentage > u8::MAX as usize {
            return None;
        }
        let data_size = payload.len().checked_add(FRAME_HEADER)?;
        let packet_capacity = stride.checked_sub(HEADER).filter(|&size| size > 0)?;
        let data_shards = data_size.div_ceil(packet_capacity);
        let last = data_size - (data_shards - 1) * packet_capacity;
        let last = u16::try_from(last).ok()?;
        let bytes = data_shards.checked_mul(HEADER)?.checked_add(data_size)?;
        let max_data_with_fec = MAX_SHARDS * 100 / (100 + percentage);
        let requested_blocks = data_shards.div_ceil(max_data_with_fec);
        let blocks = requested_blocks.min(MAX_BLOCKS);
        let percentage = if requested_blocks > MAX_BLOCKS {
            0
        } else {
            percentage
        };
        // Preserve the previous sender's byte-based alignment of all but the last block.
        let shards_per_block = (bytes / blocks).div_ceil(stride);
        if shards_per_block > MAX_DATA_WITHOUT_FEC {
            return None;
        }
        let [latency_lo, latency_hi] = latency.to_le_bytes();
        let [last_lo, last_hi] = last.to_le_bytes();
        let short = [
            1, latency_lo, latency_hi, frame_type, last_lo, last_hi, 0, 0,
        ];
        let output = grow(&mut self.frame, data_shards.checked_mul(stride)?)?;
        let (output, padding) = output.split_at_mut(bytes);
        padding.fill(0);
        let mut header = short.as_slice();
        let mut video = payload;
        for packet in output.chunks_mut(stride) {
            let (rtp, data) = packet.split_at_mut(HEADER);
            rtp.fill(0);
            let (prefix, body) = data.split_at_mut(header.len().min(data.len()));
            let (head, rest) = header.split_at(prefix.len());
            prefix.copy_from_slice(head);
            header = rest;
            let (head, rest) = video.split_at(body.len());
            body.copy_from_slice(head);
            video = rest;
        }
        self.layout = Some(FrameLayout {
            stride,
            data_shards,
            shards_per_block,
            blocks,
            percentage,
            min_parity,
            encrypted,
        });
        Some(FrameInfo {
            bytes,
            blocks,
            requested_blocks,
        })
    }

    pub(crate) fn block(
        &mut self,
        index: usize,
        frame: u32,
        sequence: u32,
        timestamp: u32,
    ) -> Option<BlockInfo> {
        let layout = self.layout.as_ref()?;
        if index >= layout.blocks {
            return None;
        }
        let stride = layout.stride;
        let (first, data_shards, fec) = layout.block_sizes(index)?;
        let count = data_shards + fec.parity;
        let data_bytes = data_shards * stride;
        let parity_bytes = fec.parity * stride;
        let prefix_bytes = if layout.encrypted { count * PREFIX } else { 0 };
        let prefix = grow(&mut self.prefixes, prefix_bytes)?;
        let parity = grow(&mut self.parity, parity_bytes)?.as_mut_ptr();
        self.packets.clear();
        self.packets.try_reserve(count).ok()?;
        let start = first * stride;
        let data = &mut self.frame[start..start + data_bytes];
        let block = ((index as u8) << 4) | (((layout.blocks - 1) as u8) << 6);
        prepare_data(data, stride, frame, sequence, block);
        let data = data.as_mut_ptr();
        // Each pointer designates one disjoint, initialized shard. All data belongs
        // to the packed frame, and parity occupies a separate reusable allocation.
        self.packets
            .extend((0..data_shards).map(|packet| unsafe { data.add(packet * stride) }));
        self.packets
            .extend((0..fec.parity).map(|packet| unsafe { parity.add(packet * stride) }));
        if fec.parity != 0
            && !unsafe { fec::encode_video(self.packets.as_ptr(), data_shards, fec.parity, stride) }
        {
            return None;
        }
        let fec_bits = (data_shards as u32) << 22 | (fec.percentage as u32) << 4;
        for (index, &packet) in self.packets.iter().enumerate() {
            let header = unsafe { &mut *packet.cast::<[u8; HEADER]>() };
            stamp_rtp(
                header,
                (sequence as u16).wrapping_add(index as u16),
                timestamp,
                frame,
                block,
                (index as u32) << 12 | fec_bits,
            );
        }
        Some(BlockInfo {
            data,
            data_bytes,
            parity,
            parity_bytes,
            packets: self.packets.as_ptr(),
            count,
            prefixes: if prefix.is_empty() {
                ptr::null_mut()
            } else {
                prefix.as_mut_ptr()
            },
            percentage: fec.percentage,
        })
    }
}

fn prepare_data(payload: &mut [u8], stride: usize, frame: u32, sequence: u32, block: u8) -> bool {
    if stride < HEADER || payload.len() < HEADER {
        return false;
    }
    let tail = payload.len() % stride;
    if tail != 0 && tail < HEADER {
        return false;
    }
    let last = (payload.len() - 1) / stride;
    for (index, packet) in payload.chunks_mut(stride).enumerate() {
        let stream_index = sequence.wrapping_add(index as u32) << 8;
        packet[16..20].copy_from_slice(&stream_index.to_le_bytes());
        packet[20..24].copy_from_slice(&frame.to_le_bytes());
        packet[24] =
            PICTURE | (if index == 0 { START } else { 0 }) | (if index == last { END } else { 0 });
        packet[26] = 0x10;
        packet[27] = block;
    }
    true
}

fn stamp_rtp(
    packet: &mut [u8; HEADER],
    sequence: u16,
    timestamp: u32,
    frame: u32,
    block: u8,
    fec: u32,
) {
    packet[0] = 0x90; // RTP version 2 and the extension flag.
    packet[2..4].copy_from_slice(&sequence.to_be_bytes());
    packet[4..8].copy_from_slice(&timestamp.to_be_bytes());
    packet[20..24].copy_from_slice(&frame.to_le_bytes());
    packet[27] = block;
    packet[28..32].copy_from_slice(&fec.to_le_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::slice;

    #[test]
    fn packetizes_short_header_and_payload_with_exact_last_length() {
        let mut storage = VideoBuffer::default();
        let info = storage
            .pack(b"abcdefghijk", 42, 2, 0x1234, 20, 0, false)
            .unwrap();
        let packed = &storage.frame[..info.bytes];
        assert_eq!(&packed[..32], &[0; 32]);
        assert_eq!(&packed[32..42], &[1, 0x34, 0x12, 2, 9, 0, 0, 0, b'a', b'b']);
        assert_eq!(&packed[42..74], &[0; 32]);
        assert_eq!(&packed[74..], b"cdefghijk");
        assert_eq!(&storage.frame[info.bytes..84], &[0]);
        let info = storage.pack(b"ab", 42, 1, 0, 20, 0, false).unwrap();
        let exact = &storage.frame[..info.bytes];
        assert_eq!(exact.len(), 42);
        assert_eq!(&exact[32..], &[1, 0, 0, 1, 10, 0, 0, 0, b'a', b'b']);
    }

    #[test]
    fn smaller_frames_reuse_storage_and_clear_previous_packet_metadata() {
        let mut storage = VideoBuffer::default();
        storage.pack(&[0x7f; 1500], 256, 5, 0, 20, 2, true).unwrap();
        let block = storage.block(0, 271, 0, 100).unwrap();
        let (address, parity, prefixes, packets) =
            (block.data, block.parity, block.prefixes, block.packets);
        storage.frame.fill(0xcd);
        let info = storage.pack(b"xyz", 37, 1, 0, 20, 2, true).unwrap();
        let next = &storage.frame[..info.bytes];
        assert_eq!(next.as_ptr(), address.cast_const());
        assert_eq!(next.len(), 3 * HEADER + FRAME_HEADER + 3);
        let actual: Vec<_> = next
            .chunks(37)
            .flat_map(|p| &p[HEADER..])
            .copied()
            .collect();
        assert_eq!(actual, [1, 0, 0, 1, 1, 0, 0, 0, b'x', b'y', b'z']);
        assert!(next.chunks(37).all(|p| p[..HEADER] == [0; HEADER]));
        assert_eq!(&storage.frame[info.bytes..3 * 37], &[0; 4]);
        let block = storage.block(0, 272, 8, 200).unwrap();
        assert_eq!(
            (block.parity, block.prefixes, block.packets),
            (parity, prefixes, packets)
        );
        assert!(storage.pack(b"x", HEADER, 1, 0, 20, 0, false).is_none());
        assert!(storage.block(0, 273, 13, 300).is_none());
    }

    #[test]
    fn data_headers_keep_padding_and_payload_and_mark_block_boundaries() {
        let mut bytes = [0x5a; 114];
        assert!(prepare_data(&mut bytes, 40, 0x1020_3040, 65536, 0x90));
        for (index, packet) in bytes.chunks(40).enumerate() {
            assert_eq!(
                &packet[16..20],
                &((65536 + index as u32) << 8).to_le_bytes()
            );
            assert_eq!(&packet[20..24], &[0x40, 0x30, 0x20, 0x10]);
            assert_eq!(packet[24], [5, 1, 3][index]);
            assert_eq!(&packet[25..28], &[0x5a, 0x10, 0x90]);
            assert!(packet[..16].iter().chain(&packet[28..]).all(|&b| b == 0x5a));
        }
        let mut invalid = [0x5a; 47];
        assert!(!prepare_data(&mut invalid, 40, 0, 0, 0));
        assert_eq!(invalid, [0x5a; 47]);
    }

    #[test]
    fn rtp_sequence_wraps_and_fec_bits_match_wire_layout() {
        let mut storage = VideoBuffer::default();
        storage.pack(b"abcdefg", 48, 2, 0, 20, 1, false).unwrap();
        let block = storage.block(0, 123, 65535, 0x1234_5678).unwrap();
        let a = unsafe { slice::from_raw_parts(block.data, 48) };
        let b = unsafe { slice::from_raw_parts(block.parity, 48) };
        assert_eq!(&a[..8], &[0x90, 0, 0xff, 0xff, 0x12, 0x34, 0x56, 0x78]);
        assert_eq!(&b[..8], &[0x90, 0, 0, 0, 0x12, 0x34, 0x56, 0x78]);
        assert_eq!(&a[8..20], &[0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0]);
        assert_eq!(&a[20..28], &[123, 0, 0, 0, 7, 0, 0x10, 0]);
        assert_eq!(&a[28..32], &[0x40, 0x01, 0x40, 0]);
        assert_eq!(&b[28..32], &[0x40, 0x11, 0x40, 0]);
        assert!(block.prefixes.is_null());
    }

    #[test]
    fn multi_block_parity_includes_data_flags_and_preserves_the_short_tail() {
        use beam_netcore::{audio_fec::multiply, video_fec::coefficient};

        let mut storage = VideoBuffer::default();
        let input = vec![0x59; 13 * 243 - FRAME_HEADER - 2];
        let info = storage.pack(&input, 45, 5, 55, 20, 2, true).unwrap();
        assert_eq!((info.blocks, info.requested_blocks), (2, 2));
        let mut sequence = 65529u32;
        for (index, data_count) in [122, 121].into_iter().enumerate() {
            let block = storage
                .block(index, 0x12345678, sequence, 0x10203040)
                .unwrap();
            assert_eq!(block.percentage, 20);
            assert_eq!(block.data_bytes, data_count * 45);
            let data = unsafe { slice::from_raw_parts(block.data, block.data_bytes) };
            let parity = unsafe { slice::from_raw_parts(block.parity, block.parity_bytes) };
            let parity_count = block.count - data_count;
            assert_eq!(parity.len(), parity_count * 45);
            assert!(!block.prefixes.is_null());
            let first = &data[..45];
            let last = &data[data.len() - 45..];
            assert_eq!(first[24], 5);
            assert_eq!(last[24], 3);
            assert_eq!(first[27], 0x40 | (index as u8) << 4);
            assert_eq!(first[2..4], (sequence as u16).to_be_bytes());
            for (row, packet) in parity.chunks_exact(45).enumerate() {
                // These bytes are not restamped after FEC. Include both NV flags
                // and video bytes in a scalar check of the generated parity.
                for offset in [16, 17, 24, 26, 32, 43, 44] {
                    let expected =
                        data.chunks_exact(45)
                            .enumerate()
                            .fold(0, |value, (col, shard)| {
                                value ^ multiply(coefficient(parity_count, row, col), shard[offset])
                            });
                    assert_eq!(packet[offset], expected);
                }
            }
            assert_eq!(last[43..45], if index == 0 { [0x59; 2] } else { [0; 2] });
            sequence += block.count as u32;
        }
    }

    #[test]
    fn oversized_frames_use_four_blocks_without_fec_until_data_count_would_overflow() {
        let mut storage = VideoBuffer::default();
        let data = vec![b'x'; 13 * 4093 - FRAME_HEADER];
        let info = storage
            .pack(&data[..data.len() - 13], 45, 2, 0, 20, 2, false)
            .unwrap();
        assert_eq!(info.blocks, 4);
        assert!(info.requested_blocks > 4);
        let block = storage.block(3, 1234, 0, 0).unwrap();
        assert_eq!(
            (block.count, block.percentage, block.parity_bytes),
            (1023, 0, 0)
        );
        assert!(storage.block(4, 1234, 0, 0).is_none());
        assert!(storage.pack(&data, 45, 2, 0, 20, 2, false).is_none());
    }
}
