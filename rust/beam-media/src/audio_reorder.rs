use beam_netcore::audio_fec::{DATA_SHARDS, TOTAL_SHARDS, recover};
use std::{array, collections::VecDeque};

pub(super) const RTP_HEADER: usize = 12;
pub(super) const AUDIO: u8 = 97;
const FEC: u8 = 127;
pub(super) const MAX_DATAGRAM: usize = 1400;
const BLOCK_WIDTH: u16 = DATA_SHARDS as u16;
pub(super) const RET_READY: i32 = 2;
pub(super) const RET_IMMEDIATE: i32 = 4;

fn before(sequence: u16, other: u16) -> bool {
    (sequence.wrapping_sub(other) as i16) < 0
}

#[derive(Default, Clone, Copy)]
struct AudioStats {
    data: u32,
    fec: u32,
    recovered: u32,
    failed_blocks: u32,
    out_of_order: u32,
    invalid_data: u32,
    invalid_fec: u32,
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Identity {
    sequence: u16,
    timestamp: u32,
    source: u32,
    payload_type: u8,
}

impl Identity {
    fn header(self, position: usize, duration: u32) -> [u8; RTP_HEADER] {
        let mut header = [0; RTP_HEADER];
        header[..2].copy_from_slice(&[0x80, self.payload_type]);
        header[2..4].copy_from_slice(&self.sequence.wrapping_add(position as u16).to_ne_bytes());
        header[4..8].copy_from_slice(
            &self
                .timestamp
                .wrapping_add(duration * position as u32)
                .to_ne_bytes(),
        );
        header[8..].copy_from_slice(&self.source.to_ne_bytes());
        header
    }
}

struct Block {
    identity: Identity,
    length: usize,
    payloads: Vec<u8>,
    headers: [[u8; RTP_HEADER]; DATA_SHARDS],
    missing: u8,
    index: usize,
    arrived_us: u64,
    allow_missing: bool,
}

impl Block {
    fn accept(&mut self, position: usize, header: &[u8], payload: &[u8]) -> bool {
        let mark = 1 << position;
        if self.missing & mark == 0 {
            return false;
        }
        if position < DATA_SHARDS {
            self.headers[position].copy_from_slice(header);
        }
        let offset = position * self.length;
        self.payloads[offset..offset + self.length].copy_from_slice(payload);
        self.missing &= !mark;
        true
    }

    fn recover(&mut self, duration: u32) -> u32 {
        let unavailable = self.missing & ((1 << DATA_SHARDS) - 1);
        if unavailable == 0 || self.missing.count_ones() > (TOTAL_SHARDS - DATA_SHARDS) as u32 {
            return 0;
        }
        let mut chunks = self.payloads.chunks_exact_mut(self.length);
        let mut shards = array::from_fn(|_| chunks.next().unwrap());
        if !recover(&mut shards, self.missing) {
            return 0;
        }
        for (position, header) in self.headers.iter_mut().enumerate() {
            if unavailable & (1 << position) != 0 {
                *header = self.identity.header(position, duration);
            }
        }
        self.missing &= !unavailable;
        unavailable.count_ones()
    }

    fn contains_next(&self, sequence: u16) -> bool {
        sequence == self.identity.sequence.wrapping_add(self.index as u16)
    }

    fn next_is_missing(&self) -> bool {
        self.missing & (1 << self.index) != 0
    }
}

pub(super) struct AudioQueue {
    blocks: VecDeque<Block>,
    buffers: Vec<Vec<u8>>,
    next: u16,
    oldest: Option<u16>,
    synchronizing: bool,
    recent_reordering: Option<u16>,
    passthrough: bool,
    stats: AudioStats,
}

impl AudioQueue {
    pub(super) fn new(passthrough: bool) -> Self {
        Self {
            blocks: VecDeque::new(),
            buffers: Vec::new(),
            next: 0,
            oldest: None,
            synchronizing: true,
            recent_reordering: None,
            passthrough,
            stats: AudioStats::default(),
        }
    }

    pub(super) fn recovered(&self) -> u32 {
        self.stats.recovered
    }

    pub(super) fn add(&mut self, packet: &[u8], duration: u32, now_us: u64) -> i32 {
        let payload_kind = packet[1];
        let header = &packet[..RTP_HEADER];
        let payload = &packet[RTP_HEADER..];
        if self.passthrough {
            return if payload_kind == AUDIO {
                RET_IMMEDIATE
            } else {
                0
            };
        }

        let (identity, position, payload) = match payload_kind {
            AUDIO if !payload.is_empty() => {
                self.stats.data = self.stats.data.wrapping_add(1);
                let sequence = u16::from_ne_bytes(header[2..4].try_into().unwrap());
                let position = usize::from(sequence % BLOCK_WIDTH);
                let timestamp = u32::from_ne_bytes(header[4..8].try_into().unwrap());
                let source = u32::from_ne_bytes(header[8..12].try_into().unwrap());
                (
                    Identity {
                        sequence: sequence - position as u16,
                        timestamp: timestamp.wrapping_sub(duration * position as u32),
                        source,
                        payload_type: AUDIO,
                    },
                    position,
                    payload,
                )
            }
            FEC if payload.len() > RTP_HEADER
                && (payload[0] as usize) < TOTAL_SHARDS - DATA_SHARDS =>
            {
                let sequence = u16::from_be_bytes([payload[2], payload[3]]);
                if sequence % BLOCK_WIDTH != 0 {
                    self.stats.invalid_fec = self.stats.invalid_fec.wrapping_add(1);
                    self.passthrough = true;
                    return 0;
                }
                self.stats.fec = self.stats.fec.wrapping_add(1);
                (
                    Identity {
                        sequence,
                        timestamp: u32::from_be_bytes(payload[4..8].try_into().unwrap()),
                        source: u32::from_be_bytes(payload[8..12].try_into().unwrap()),
                        payload_type: payload[1],
                    },
                    DATA_SHARDS + usize::from(payload[0]),
                    &payload[RTP_HEADER..],
                )
            }
            FEC => {
                self.stats.invalid_fec = self.stats.invalid_fec.wrapping_add(1);
                return 0;
            }
            _ => {
                self.stats.invalid_data = self.stats.invalid_data.wrapping_add(1);
                return 0;
            }
        };

        let Some(oldest) = self.oldest else {
            // Start playback at the next complete block boundary.
            self.next = identity.sequence.wrapping_add(BLOCK_WIDTH);
            self.oldest = Some(self.next);
            return 0;
        };
        if before(identity.sequence, oldest) {
            if payload_kind == AUDIO && !self.synchronizing {
                self.recent_reordering = Some(identity.sequence.wrapping_add(position as u16));
                self.stats.out_of_order = self.stats.out_of_order.wrapping_add(1);
            }
            return 0;
        }
        if self
            .recent_reordering
            .is_some_and(|recent| before(oldest, recent))
        {
            self.recent_reordering = None;
        }

        let index = self
            .blocks
            .iter()
            .position(|block| {
                block.identity.sequence == identity.sequence
                    || before(identity.sequence, block.identity.sequence)
            })
            .unwrap_or(self.blocks.len());
        if self
            .blocks
            .get(index)
            .is_none_or(|block| block.identity.sequence != identity.sequence)
        {
            let mut payloads = self.buffers.pop().unwrap_or_default();
            payloads.resize(TOTAL_SHARDS * payload.len(), 0);
            self.blocks.insert(
                index,
                Block {
                    identity,
                    length: payload.len(),
                    payloads,
                    headers: [[0; RTP_HEADER]; DATA_SHARDS],
                    missing: (1 << TOTAL_SHARDS) - 1,
                    index: 0,
                    arrived_us: now_us,
                    allow_missing: false,
                },
            );
        }
        let block = &mut self.blocks[index];
        if block.length != payload.len() {
            self.stats.invalid_fec = self.stats.invalid_fec.wrapping_add(1);
            self.passthrough = true;
            return 0;
        }
        if block.identity != identity || !block.accept(position, header, payload) {
            return 0;
        }
        if index == 0
            && payload_kind == AUDIO
            && block.contains_next(self.next)
            && position == block.index
        {
            self.advance();
            return RET_IMMEDIATE;
        }
        self.stats.recovered = self.stats.recovered.wrapping_add(block.recover(duration));
        if !self.ready() {
            self.handle_loss(duration, now_us);
        }
        if self.ready() { RET_READY } else { 0 }
    }

    fn handle_loss(&mut self, duration: u32, now_us: u64) {
        let has_future = self.blocks.len() > 1;
        let Some(head) = self.blocks.front_mut() else {
            return;
        };
        if before(self.next, head.identity.sequence) {
            self.next = head.identity.sequence;
            self.oldest = Some(self.next);
            return;
        }
        // Keep Moonlight's existing reordering window on the wire.
        if has_future
            && (self.recent_reordering.is_none()
                || now_us.saturating_sub(head.arrived_us)
                    > u64::from(duration * DATA_SHARDS as u32) + 10_000)
        {
            self.stats.failed_blocks = self.stats.failed_blocks.wrapping_add(1);
            head.allow_missing = true;
        }
    }

    fn ready(&self) -> bool {
        self.blocks.front().is_some_and(|head| {
            head.contains_next(self.next) && (head.allow_missing || !head.next_is_missing())
        })
    }

    fn advance(&mut self) {
        let head = self.blocks.front_mut().unwrap();
        head.index += 1;
        self.next = self.next.wrapping_add(1);
        if head.index == DATA_SHARDS {
            let block = self.blocks.pop_front().unwrap();
            self.oldest = Some(block.identity.sequence.wrapping_add(BLOCK_WIDTH));
            self.synchronizing = false;
            if self.buffers.len() < 4 {
                self.buffers.push(block.payloads);
            }
        }
    }

    pub(super) fn pop(&mut self, output: &mut [u8]) -> Option<usize> {
        if !self.ready() {
            return None;
        }
        let block = self.blocks.front().unwrap();
        let length = if block.next_is_missing() {
            0
        } else {
            let length = RTP_HEADER + block.length;
            let output = output.get_mut(..length)?;
            output[..RTP_HEADER].copy_from_slice(&block.headers[block.index]);
            let offset = block.index * block.length;
            output[RTP_HEADER..].copy_from_slice(&block.payloads[offset..offset + block.length]);
            length
        };
        self.advance();
        Some(length)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use beam_netcore::audio_fec::{COEFFICIENTS, multiply};

    fn audio(sequence: u16, data: u8) -> [u8; RTP_HEADER + 1] {
        let mut result = [data; RTP_HEADER + 1];
        let identity = Identity {
            sequence,
            timestamp: u32::from(sequence) * 5,
            source: 19,
            payload_type: AUDIO,
        };
        result[..RTP_HEADER].copy_from_slice(&identity.header(0, 5));
        result
    }

    fn parity(base: u16, row: usize, data: &[u8; DATA_SHARDS]) -> [u8; 2 * RTP_HEADER + 1] {
        let mut packet = [0; 2 * RTP_HEADER + 1];
        packet[1] = FEC;
        packet[12] = row as u8;
        packet[13] = AUDIO;
        packet[14..16].copy_from_slice(&base.to_be_bytes());
        packet[16..20].copy_from_slice(&(u32::from(base) * 5).to_be_bytes());
        packet[20..24].copy_from_slice(&19u32.to_be_bytes());
        packet[24] = data
            .iter()
            .zip(COEFFICIENTS[row])
            .fold(0, |sum, (&byte, coefficient)| {
                sum ^ multiply(byte, coefficient)
            });
        packet
    }

    #[test]
    fn restores_two_missing_packets_and_delivers_them_in_order_across_wrap() {
        let mut queue = AudioQueue::new(false);
        assert_eq!(queue.add(&audio(65532, 0), 5, 0), 0);
        assert_eq!(queue.add(&audio(0, 25), 5, 5_000), RET_IMMEDIATE);
        assert_eq!(queue.add(&audio(3, 77), 5, 20_000), 0);
        assert_eq!(queue.add(&audio(3, 88), 5, 20_001), 0);
        let payloads = [25, 132, 241, 77];
        assert_eq!(queue.add(&parity(0, 0, &payloads), 5, 21_000), 0);
        assert_eq!(queue.add(&parity(0, 1, &payloads), 5, 22_000), RET_READY);
        let mut output = [0; RTP_HEADER + 1];
        for (position, &payload) in payloads.iter().enumerate().skip(1) {
            assert_eq!(queue.pop(&mut output), Some(output.len()));
            assert_eq!(output, audio(position as u16, payload));
        }
        assert_eq!(queue.pop(&mut output), None);
        assert_eq!(queue.stats.recovered, 2);
    }

    #[test]
    fn reports_missing_audio_but_delivers_remaining_packets() {
        let mut queue = AudioQueue::new(false);
        assert_eq!(queue.add(&audio(4, 0), 5, 0), 0);
        assert_eq!(queue.add(&audio(8, 8), 5, 5_000), RET_IMMEDIATE);
        assert_eq!(queue.add(&audio(11, 11), 5, 20_000), 0);
        assert_eq!(queue.add(&audio(12, 12), 5, 25_000), RET_READY);
        let mut output = [0; RTP_HEADER + 1];
        assert_eq!(queue.pop(&mut output), Some(0));
        assert_eq!(queue.pop(&mut output), Some(0));
        assert_eq!(queue.pop(&mut output), Some(output.len()));
        assert_eq!(output, audio(11, 11));
        assert_eq!(queue.pop(&mut output), Some(output.len()));
        assert_eq!(output, audio(12, 12));
        assert_eq!(queue.stats.failed_blocks, 1);
    }
}
