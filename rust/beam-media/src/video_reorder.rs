use super::{
    VideoCodec,
    video_packet::{Assembler, Control},
};
use beam_netcore::video_fec;
use std::array;

const RTP_HEADER: usize = 12;
const RTP_MAX_HEADER: usize = 16;
pub(super) const NV_HEADER: usize = 16;
pub(super) const SOF: u8 = 4;
pub(super) const EOF: u8 = 2;
pub(super) const PICTURE: u8 = 1;
const REORDER_COOLDOWN_US: u64 = 300_000_000;

#[derive(Clone, Copy)]
struct Header {
    frame: u32,
    sequence: u16,
    base: u16,
    index: usize,
    data: usize,
    parity: usize,
    rate: u8,
    block: u8,
    last_block: u8,
}

pub(super) fn offset(rtp_flags: u8) -> usize {
    if rtp_flags & 0x10 != 0 {
        RTP_MAX_HEADER
    } else {
        RTP_HEADER
    }
}

impl Header {
    fn parse(bytes: &[u8], multi_fec: bool) -> Option<Self> {
        let nv = bytes.get(offset(*bytes.first()?)..)?.get(..NV_HEADER)?;
        let frame = u32::from_le_bytes(nv[4..8].try_into().ok()?);
        let fec = u32::from_le_bytes(nv[12..16].try_into().ok()?);
        let data = (fec >> 22) as usize;
        let rate = (fec >> 4) as u8;
        let parity = (data * usize::from(rate)).div_ceil(100);
        let index = ((fec >> 12) & 0x3ff) as usize;
        let blocks = if multi_fec { nv[11] } else { 0 };
        let block = (blocks >> 4) & 3;
        let last_block = blocks >> 6;
        if data == 0
            || (parity != 0 && index >= data + parity)
            || block > last_block
            || (parity != 0 && data + parity > video_fec::MAX_SHARDS)
        {
            return None;
        }
        let sequence = u16::from_ne_bytes(bytes[2..4].try_into().ok()?);
        Some(Self {
            frame,
            sequence,
            base: sequence.wrapping_sub(index as u16),
            index,
            data,
            parity,
            rate,
            block,
            last_block,
        })
    }

    fn same_block(self, other: Self) -> bool {
        self.base == other.base
            && self.data == other.data
            && self.parity == other.parity
            && self.rate == other.rate
            && self.last_block == other.last_block
    }
}

fn before(left: u16, right: u16) -> bool {
    (left.wrapping_sub(right) as i16) < 0
}

#[derive(Clone, Copy)]
pub(super) struct Callbacks {
    pub seen: extern "C" fn(u32),
    pub complete: fn(u32),
    pub report: fn(&[u8; 21]),
    pub now_us: unsafe extern "C" fn() -> u64,
}

pub(super) struct Packet {
    bytes: Vec<u8>,
    prefix: usize,
    length: usize,
    pub(super) received_us: u64,
}

impl Packet {
    pub(super) fn bytes(&self) -> &[u8] {
        &self.bytes[self.prefix..self.prefix + self.length]
    }

    fn bytes_mut(&mut self) -> &mut [u8] {
        &mut self.bytes[self.prefix..self.prefix + self.length]
    }

    fn padded(&mut self, capacity: usize) -> &mut [u8] {
        self.bytes.truncate(self.prefix + self.length);
        self.bytes.resize(self.prefix + capacity, 0);
        &mut self.bytes[self.prefix..]
    }

    pub(super) fn empty(capacity: usize, received_us: u64) -> Option<Self> {
        let mut bytes = Vec::new();
        bytes.try_reserve_exact(capacity).ok()?;
        Some(Self {
            bytes,
            prefix: 0,
            length: 0,
            received_us,
        })
    }

    pub(super) fn buffer(&mut self) -> *mut u8 {
        self.bytes.as_mut_ptr()
    }

    /// UDP receive initialized `length` bytes within the allocation.
    pub(super) unsafe fn received(&mut self, length: usize) -> &mut [u8] {
        debug_assert!(length <= self.bytes.capacity());
        unsafe { self.bytes.set_len(length) };
        &mut self.bytes
    }

    pub(super) fn rtp_ready(&mut self, prefix: usize) {
        self.prefix = prefix;
        self.length = self.bytes.len() - prefix;
        // FEC operates on the same host-order RTP bytes as the native receiver.
        let bytes = self.bytes_mut();
        bytes[2..4].reverse();
        bytes[4..8].reverse();
        bytes[8..12].reverse();
    }
}

#[derive(Default)]
struct Stats {
    data: u32,
    fec: u32,
    recovered: u32,
    failed: u32,
    out_of_order: u32,
    invalid: u32,
    invalid_fec: u32,
}

struct Block {
    header: Header,
    prefix: [u8; RTP_HEADER],
    first_us: u64,
    highest: usize,
    next_contiguous: usize,
    received_data: usize,
    received_parity: usize,
}

impl Block {
    fn count(&self) -> usize {
        self.received_data + self.received_parity
    }

    fn report(&self, callbacks: &Callbacks) {
        let h = self.header;
        let mut bytes = [0; 21];
        bytes[..4].copy_from_slice(&h.frame.to_be_bytes());
        let fields = [
            h.base.wrapping_add(self.highest as u16),
            h.base.wrapping_add(self.next_contiguous as u16),
            (self.highest + 1 - self.count()) as u16,
            h.data as u16,
            h.parity as u16,
            self.received_data as u16,
            self.received_parity as u16,
        ];
        for (target, field) in bytes[4..18].chunks_exact_mut(2).zip(fields) {
            target.copy_from_slice(&field.to_be_bytes());
        }
        bytes[18..].copy_from_slice(&[h.rate, h.block, h.last_block + 1]);
        (callbacks.report)(&bytes);
    }
}

pub(super) struct VideoQueue {
    multi_fec: bool,
    legacy_fec: bool,
    frame: u32,
    expected_block: u8,
    frame_last_block: u8,
    cutoff: Option<u16>,
    reported: bool,
    reordered_since: Option<u64>,
    block: Option<Block>,
    slots: Vec<Option<Packet>>,
    complete: Vec<Packet>,
    assembler: Assembler,
    callbacks: Callbacks,
    stats: Stats,
}

impl VideoQueue {
    fn new(multi_fec: bool, legacy_fec: bool, assembler: Assembler, callbacks: Callbacks) -> Self {
        Self {
            multi_fec,
            legacy_fec,
            frame: 1,
            expected_block: 0,
            frame_last_block: 0,
            cutoff: None,
            reported: false,
            reordered_since: None,
            block: None,
            slots: Vec::new(),
            complete: Vec::new(),
            assembler,
            callbacks,
            stats: Stats::default(),
        }
    }

    pub(super) fn activate(
        version: [i32; 3],
        codec: VideoCodec,
        sunshine: bool,
        rfi: bool,
        control: Control,
        callbacks: Callbacks,
    ) -> Self {
        let assembler = Assembler::new(version, codec, sunshine, rfi, control);
        assembler.activate();
        Self::new(
            version >= [7, 1, 431],
            version[0] >= 5,
            assembler,
            callbacks,
        )
    }

    pub(super) fn frame(&self) -> u32 {
        self.frame
    }

    pub(super) fn recovered(&self) -> u32 {
        self.stats.recovered
    }

    pub(super) fn has_incomplete_predecessor(&self, packet: &Packet) -> bool {
        if self.block.is_none() && self.expected_block == 0 {
            return false;
        }
        let bytes = packet.bytes();
        let Some(flags) = bytes.first() else {
            return false;
        };
        let frame_at = offset(*flags) + 4;
        bytes.get(frame_at..frame_at + 4).is_some_and(|frame| {
            u32::from_le_bytes(frame.try_into().unwrap()) == self.frame.wrapping_add(1)
        })
    }

    fn abandon_block(&mut self, callbacks: &Callbacks) {
        if let Some(old) = self.block.take() {
            old.report(callbacks);
            crate::network_observation::record_packet_block(
                old.header.data,
                old.header.data - old.received_data,
                0,
            );
            self.stats.failed = self.stats.failed.wrapping_add(1);
        }
        self.slots.clear();
        self.complete.clear();
    }

    fn advance_frame(&mut self, frame: u32) {
        self.frame = frame;
        self.expected_block = 0;
        self.reported = false;
    }

    fn accept_block(
        &mut self,
        header: Header,
        prefix: [u8; RTP_HEADER],
        received_us: u64,
        callbacks: &Callbacks,
    ) -> bool {
        if before(header.frame as u16, self.frame as u16)
            || self
                .cutoff
                .is_some_and(|cutoff| before(header.sequence, cutoff))
            || (header.frame == self.frame && header.block < self.expected_block)
        {
            return false;
        }
        if header.frame == self.frame
            && header.block == self.expected_block
            && let Some(current) = &self.block
        {
            return current.header.same_block(header);
        }
        let differs = self.frame != header.frame;
        let expected = if differs { 0 } else { self.expected_block };
        if header.block != expected {
            self.abandon_block(callbacks);
            if differs || !self.reported {
                self.assembler.lost(header.frame);
            }
            self.advance_frame(header.frame.wrapping_add(1));
            return false;
        }
        if differs {
            self.abandon_block(callbacks);
            if self.frame.wrapping_add(1) != header.frame || !self.reported {
                self.assembler.lost(header.frame.wrapping_sub(1));
            }
            self.advance_frame(header.frame);
        } else if expected != 0 && self.frame_last_block != header.last_block {
            return false;
        }
        self.frame_last_block = header.last_block;
        self.reported = false;
        self.slots.resize_with(header.data + header.parity, || None);
        self.cutoff = Some(header.base);
        self.block = Some(Block {
            header,
            prefix,
            first_us: if received_us != 0 {
                received_us
            } else {
                unsafe { (callbacks.now_us)() }
            },
            highest: 0,
            next_contiguous: 0,
            received_data: 0,
            received_parity: 0,
        });
        self.stats.data = self.stats.data.wrapping_add(header.data as u32);
        self.stats.fec = self.stats.fec.wrapping_add(header.parity as u32);
        (callbacks.seen)(header.frame);
        true
    }

    fn insert(
        &mut self,
        header: Header,
        mut packet: Packet,
        packet_size: usize,
        speculative: bool,
        callbacks: &Callbacks,
    ) {
        let Some(block) = self.block.as_mut() else {
            return;
        };
        packet.received_us = block.first_us;
        let pts = rtp_time(packet.bytes());
        if block.count() != 0 && header.index < block.highest {
            self.stats.out_of_order = self.stats.out_of_order.wrapping_add(1);
            self.reordered_since = Some(pts);
        } else if self
            .reordered_since
            .is_some_and(|since| pts > since + REORDER_COOLDOWN_US)
        {
            self.reordered_since = None;
        }
        if header.index == block.next_contiguous && block.count() == block.next_contiguous {
            block.next_contiguous += 1;
            self.cutoff = Some(header.sequence.wrapping_add(1));
        }
        block.highest = block.highest.max(header.index);
        if header.index < header.data {
            block.received_data += 1;
        } else {
            block.received_parity += 1;
        }
        self.slots[header.index] = Some(packet);
        if block.count() < header.data {
            if speculative
                && !self.reported
                && self.reordered_since.is_none()
                && block.highest + 1 - block.count() > header.parity
            {
                self.reported = true;
                self.assembler.lost(header.frame);
            }
            return;
        }
        if self.reported && self.reordered_since.is_none() {
            self.reordered_since = Some(pts);
        }
        let missing = header.data - block.received_data;
        let mut recovered = 0;
        if missing != 0 {
            if !self.legacy_fec {
                return;
            }
            block.report(callbacks);
            if let Some(count) = recover(block, &mut self.slots, packet_size) {
                recovered = count;
                self.stats.recovered = self.stats.recovered.wrapping_add(count);
            } else {
                self.stats.invalid_fec = self.stats.invalid_fec.wrapping_add(1);
                return;
            }
        }
        crate::network_observation::record_packet_block(header.data, missing, recovered);
        self.complete.extend(
            self.slots[..header.data]
                .iter_mut()
                .filter_map(Option::take),
        );
        self.slots.clear();
        self.block = None;
        if header.block == header.last_block {
            (callbacks.complete)(header.frame);
            self.assembler
                .submit(header.frame, &mut self.complete, callbacks.now_us);
            self.advance_frame(header.frame.wrapping_add(1));
        } else {
            self.expected_block += 1;
        }
    }
}

fn rtp_time(bytes: &[u8]) -> u64 {
    u64::from(u32::from_ne_bytes(bytes[4..8].try_into().unwrap())) * 1000 / 90
}

fn recover(block: &Block, slots: &mut [Option<Packet>], packet_size: usize) -> Option<u32> {
    let header = block.header;
    let total = slots.len();
    let capacity = packet_size + RTP_MAX_HEADER;
    let mut missing = [0u8; video_fec::MAX_SHARDS];
    let mut replacement = Vec::new();
    for (index, slot) in slots.iter().enumerate() {
        if slot.is_none() {
            missing[index] = 1;
            if index < header.data {
                replacement.push((index, Packet::empty(capacity, block.first_us)?));
            }
        }
    }
    let mut shards: [&mut [u8]; video_fec::MAX_SHARDS] = array::from_fn(|_| &mut [][..]);
    for (index, packet) in slots.iter_mut().enumerate() {
        if let Some(packet) = packet {
            shards[index] = packet.padded(capacity);
        }
    }
    for (index, packet) in &mut replacement {
        shards[*index] = packet.padded(capacity);
    }
    if !video_fec::recover(&mut shards[..total], header.data, &missing[..total]) {
        return None;
    }
    let data_start = offset(block.prefix[0]);
    for (index, packet) in &mut replacement {
        // Read the reconstructed shard without clearing the bytes written by FEC.
        let bytes = &mut packet.bytes;
        let flags = bytes[data_start + 8];
        let needed = match (*index == 0, *index + 1 == header.data) {
            (true, true) => SOF | EOF,
            (true, false) => SOF,
            (false, true) => EOF,
            (false, false) => PICTURE,
        };
        if flags & needed != needed || flags & !(SOF | EOF | PICTURE) != 0 {
            return None;
        }
        bytes[0] = block.prefix[0];
        bytes[2..4].copy_from_slice(&header.base.wrapping_add(*index as u16).to_ne_bytes());
        bytes[4..RTP_HEADER].copy_from_slice(&block.prefix[4..]);
        bytes[data_start + 4..data_start + 8].copy_from_slice(&header.frame.to_ne_bytes());
        bytes[data_start + 11] = (header.last_block << 6) | (header.block << 4);
        packet.length = packet_size + data_start;
    }
    let count = replacement.len() as u32;
    for (index, packet) in replacement {
        slots[index] = Some(packet);
    }
    Some(count)
}

impl VideoQueue {
    /// Rejected packets return their allocation to the socket reader.
    pub(super) fn push(
        &mut self,
        mut packet: Packet,
        packet_size: usize,
        speculative: bool,
    ) -> Option<Packet> {
        let received_us = packet.received_us;
        let input = packet.bytes_mut();
        let Some(mut header) = Header::parse(input, self.multi_fec) else {
            self.stats.invalid = self.stats.invalid.wrapping_add(1);
            return Some(packet);
        };
        // With FEC disabled, some hosts leave the shard index unset after the
        // first packet. Use the active block's RTP sequence range in that case.
        if header.rate == 0
            && let Some(block) = &self.block
            && block.header.rate == 0
            && block.header.frame == header.frame
            && block.header.block == header.block
        {
            header.base = block.header.base;
            header.index = usize::from(header.sequence.wrapping_sub(header.base));
        }
        if header.index >= header.data + header.parity {
            self.stats.invalid = self.stats.invalid.wrapping_add(1);
            return Some(packet);
        }
        let Some(prefix) = input.first_chunk::<RTP_HEADER>().copied() else {
            return Some(packet);
        };
        let callbacks = self.callbacks;
        if !self.accept_block(header, prefix, received_us, &callbacks)
            || self.slots[header.index].is_some()
        {
            return Some(packet);
        }
        if !self.multi_fec {
            let nv = offset(input[0]);
            input[nv + 10] = 0x10;
            input[nv + 11] = 0;
        }
        self.insert(header, packet, packet_size, speculative, &callbacks);
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    const PACKET_SIZE: usize = 32;
    const BUFFER_SIZE: usize = PACKET_SIZE + RTP_MAX_HEADER;

    #[derive(Debug, PartialEq)]
    enum Event {
        Complete(u32),
        RequestKey,
    }

    thread_local! {
        static EVENTS: RefCell<Vec<Event>> = const { RefCell::new(Vec::new()) };
    }

    fn packets() -> Vec<Event> {
        EVENTS.with(|events| std::mem::take(&mut *events.borrow_mut()))
    }

    extern "C" fn seen(_: u32) {}
    fn complete(frame: u32) {
        EVENTS.with(|events| events.borrow_mut().push(Event::Complete(frame)));
    }
    unsafe extern "C" fn request_key() {
        EVENTS.with(|events| events.borrow_mut().push(Event::RequestKey));
    }
    unsafe extern "C" fn saw_key() {}
    unsafe extern "C" fn invalidate(_: u32, _: u32) {}
    unsafe extern "C" fn received(_: u32, _: bool) {}
    fn report(_: &[u8; 21]) {}
    unsafe extern "C" fn now() -> u64 {
        2
    }

    const CONTROL: Control = Control {
        request_key,
        saw_key,
        invalidate,
        received,
    };

    fn queue(multi_fec: bool, with_fec: bool) -> VideoQueue {
        VideoQueue::new(
            multi_fec,
            with_fec,
            Assembler::new([7, 1, 431], VideoCodec::Av1, true, false, CONTROL),
            Callbacks {
                seen,
                complete,
                report,
                now_us: now,
            },
        )
    }

    fn push(
        queue: &mut VideoQueue,
        frame: u32,
        sequence: u16,
        data: u32,
        index: u32,
        blocks: u8,
        flags: u8,
        key: bool,
    ) -> bool {
        let mut packet = vec![0; BUFFER_SIZE];
        packet[0] = 0x90;
        packet[2..4].copy_from_slice(&sequence.to_ne_bytes());
        let spi = u32::from(sequence.wrapping_sub(65534)) << 8;
        packet[16..20].copy_from_slice(&spi.to_le_bytes());
        packet[20..24].copy_from_slice(&frame.to_le_bytes());
        packet[24] = flags;
        packet[27] = blocks;
        packet[28..32].copy_from_slice(&((data << 22) | (index << 12)).to_le_bytes());
        let first = flags & SOF != 0 && (blocks >> 4) & 3 == 0;
        let single = first && flags & EOF != 0 && blocks == 0;
        let payload = if first {
            let last_length = if single { 10 } else { 2 };
            packet[32..40].copy_from_slice(&[
                1,
                0,
                0,
                if key { 2 } else { 1 },
                last_length,
                0,
                0,
                0,
            ]);
            40
        } else {
            32
        };
        packet[payload..payload + 2].copy_from_slice(&sequence.to_ne_bytes());
        let packet = Packet {
            bytes: packet,
            prefix: 0,
            length: BUFFER_SIZE,
            received_us: 0,
        };
        queue.push(packet, PACKET_SIZE, false).is_none()
    }

    fn check_frame(queue: &VideoQueue, expected: u32, key: bool, sequences: &[u16]) {
        let mut unit = queue
            .assembler
            .pop_ready()
            .expect("frame was delivered to the decoder");
        assert_eq!(unit.sequence(), expected);
        assert_eq!(unit.keyframe(), key);
        let mut buffer = vec![0xff; 256];
        let bytes = unit.assemble(&mut buffer).expect("assembled payload");
        let length = bytes.len();
        let last = sequences.len() - 1;
        let mut offset = 0;
        for (index, sequence) in sequences.iter().enumerate() {
            assert_eq!(&bytes[offset..offset + 2], &sequence.to_ne_bytes());
            offset += if index == last {
                2
            } else if index == 0 {
                8
            } else {
                16
            };
        }
        assert_eq!(offset, length);
        assert!(buffer[length..].iter().all(|&byte| byte == 0));
        unit.accept();
    }

    #[test]
    fn stages_multiple_blocks_in_order_through_sequence_wrap_and_rejects_duplicates() {
        let mut queue = queue(true, true);
        assert!(push(&mut queue, 1, 65535, 2, 1, 0x40, EOF, true));
        assert!(!push(&mut queue, 1, 65535, 2, 1, 0x40, EOF, true));
        assert!(push(&mut queue, 1, 65534, 2, 0, 0x40, SOF, true));
        assert!(packets().is_empty());
        assert!(push(&mut queue, 1, 0, 1, 0, 0x50, SOF | EOF, true));
        assert_eq!(packets(), [Event::Complete(1)]);
        check_frame(&queue, 1, true, &[65534, 65535, 0]);
    }

    #[test]
    fn a_rejected_datagram_returns_its_receive_buffer() {
        let mut queue = queue(true, true);
        let mut packet = Packet::empty(BUFFER_SIZE, 0).unwrap();
        let address = packet.buffer();
        unsafe {
            address.write_bytes(0, RTP_HEADER);
            packet.received(RTP_HEADER);
        }
        packet.rtp_ready(0);
        let mut rejected = queue.push(packet, PACKET_SIZE, false).unwrap();
        assert_eq!(rejected.buffer(), address);
    }

    #[test]
    fn a_prefixed_packet_exposes_and_pads_only_the_rtp_shard() {
        const PREFIX: usize = crate::packet_crypto::VIDEO_PREFIX;
        let mut packet = Packet::empty(PREFIX + BUFFER_SIZE, 0).unwrap();
        let address = packet.buffer();
        unsafe {
            address.write_bytes(0xab, PREFIX);
            address.add(PREFIX).write_bytes(0, RTP_HEADER);
            packet.received(PREFIX + RTP_HEADER)[PREFIX + 2..PREFIX + 4]
                .copy_from_slice(&0x1234_u16.to_be_bytes());
        }
        packet.rtp_ready(PREFIX);
        assert_eq!(packet.bytes().as_ptr(), unsafe { address.add(PREFIX) });
        assert_eq!(&packet.padded(BUFFER_SIZE)[2..4], &0x1234_u16.to_ne_bytes());
        assert!(
            packet.padded(BUFFER_SIZE)[RTP_HEADER..]
                .iter()
                .all(|&byte| byte == 0)
        );
        assert_eq!(&packet.bytes[..PREFIX], &[0xab; PREFIX]);
        assert_eq!(packet.bytes().len(), RTP_HEADER);
        assert_eq!(packet.buffer(), address);
    }

    #[test]
    fn a_missing_block_discards_the_frame_and_allows_the_next_one() {
        let mut queue = queue(true, true);
        assert!(push(&mut queue, 1, 10, 2, 0, 0x40, SOF, true));
        assert!(!push(&mut queue, 1, 12, 1, 0, 0x50, SOF | EOF, true));
        assert!(push(&mut queue, 2, 13, 1, 0, 0, SOF | EOF, true));
        assert_eq!(packets(), [Event::Complete(2)]);
        check_frame(&queue, 2, true, &[13]);
        assert_eq!(queue.stats.failed, 1);
    }

    #[test]
    fn uses_the_rtp_sequence_for_an_existing_block_without_fec() {
        let mut queue = queue(false, false);
        assert!(push(&mut queue, 1, 100, 3, 0, 0, SOF, true));
        assert!(push(&mut queue, 1, 102, 3, 0, 0, EOF, true));
        assert!(push(&mut queue, 1, 101, 3, 0, 0, PICTURE, true));
        assert_eq!(packets(), [Event::Complete(1)]);
        check_frame(&queue, 1, true, &[100, 101, 102]);
    }

    #[test]
    fn decoder_failure_flushes_pending_frames_and_waits_for_a_new_keyframe() {
        let mut queue = queue(true, true);
        assert!(push(&mut queue, 1, 10, 1, 0, 0, SOF | EOF, true));
        assert!(push(&mut queue, 2, 11, 1, 0, 0, SOF | EOF, false));
        drop(queue.assembler.pop_ready().expect("undecodable frame"));
        assert!(queue.assembler.pop_ready().is_none());
        assert!(push(&mut queue, 3, 12, 1, 0, 0, SOF | EOF, false));
        assert!(queue.assembler.pop_ready().is_none());
        assert!(push(&mut queue, 4, 13, 1, 0, 0, SOF | EOF, true));
        check_frame(&queue, 4, true, &[13]);
        assert_eq!(
            packets(),
            [
                Event::Complete(1),
                Event::Complete(2),
                Event::RequestKey,
                Event::Complete(3),
                Event::Complete(4)
            ]
        );
    }

    #[test]
    fn queue_overflow_drops_the_backlog_and_recovers_on_the_next_keyframe() {
        let mut queue = queue(true, true);
        let overflow = super::super::video_packet::QUEUE_LIMIT as u32 + 1;
        for frame in 1..=overflow {
            assert!(push(
                &mut queue,
                frame,
                frame as u16,
                1,
                0,
                0,
                SOF | EOF,
                frame == 1
            ));
        }
        assert!(queue.assembler.pop_ready().is_none());
        assert_eq!(packets().last(), Some(&Event::RequestKey));
        let frame = overflow + 1;
        assert!(push(
            &mut queue,
            frame,
            frame as u16,
            1,
            0,
            0,
            SOF | EOF,
            true
        ));
        check_frame(&queue, frame, true, &[frame as u16]);
    }
}
