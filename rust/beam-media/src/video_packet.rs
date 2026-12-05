use super::{
    VideoCodec,
    video_payload::{AnnexB, FrameHeader},
    video_reorder::{EOF, NV_HEADER, PICTURE, Packet, SOF, offset},
};
use std::{
    collections::VecDeque,
    sync::{Arc, Condvar, Mutex},
};

// FFmpeg may read past the last compressed byte in its bitstream parser.
const PADDING: usize = 64;
const MAX_FRAME: usize = 16 * 1024 * 1024;
pub(super) const QUEUE_LIMIT: usize = 6;
const MAX_DECODE_QUEUE_AGE: std::time::Duration = std::time::Duration::from_millis(64);
const DROP_LIMIT: u32 = 120;
const SPI_MASK: u32 = (1 << 24) - 1;

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Control {
    pub request_key: unsafe extern "C" fn(),
    pub saw_key: unsafe extern "C" fn(),
    pub invalidate: unsafe extern "C" fn(u32, u32),
    pub received: unsafe extern "C" fn(u32, bool),
}

struct PacketView<'a> {
    frame: u32,
    spi: u32,
    flags: u8,
    block: u8,
    last_block: u8,
    ltr: bool,
    payload: &'a [u8],
}

impl<'a> PacketView<'a> {
    fn parse(packet: &'a Packet) -> Option<Self> {
        let bytes = packet.bytes();
        let (nv, payload) = bytes
            .get(offset(*bytes.first()?)..)?
            .split_at_checked(NV_HEADER)?;
        Some(Self {
            frame: u32::from_le_bytes(nv[4..8].try_into().ok()?),
            spi: u32::from_le_bytes(nv[..4].try_into().ok()?) >> 8,
            flags: nv[8],
            block: (nv[11] >> 4) & 3,
            last_block: nv[11] >> 6,
            ltr: nv[9] & 1 != 0,
            payload,
        })
    }
}

struct Layout {
    codec: VideoCodec,
    header: FrameHeader,
    length: usize,
    last_payload: usize,
    last_spi: u32,
    ltr: bool,
    key: bool,
}

impl Layout {
    fn inspect(
        codec: VideoCodec,
        version: [i32; 3],
        sunshine: bool,
        frame: u32,
        packets: &[Packet],
        last_spi: u32,
    ) -> Option<Self> {
        let first = PacketView::parse(packets.first()?)?;
        let header = FrameHeader::parse(first.payload, version, sunshine)?;
        let first_payload = &first.payload[header.bytes..];
        let (first_bytes, key) = if codec == VideoCodec::Av1 {
            (first_payload.len(), header.frame_type == 2)
        } else {
            AnnexB::first(first_payload, codec)?.fold((0, false), |(bytes, key), span| {
                (bytes + span.range.len(), key || span.reference)
            })
        };
        let mut expected_spi = last_spi.wrapping_add(1) & SPI_MASK;
        let mut block = 0;
        let mut starts_block = true;
        let mut length = 0;
        let mut last_payload = 0;
        let mut ltr = false;
        for (index, packet) in packets.iter().enumerate() {
            let cur = PacketView::parse(packet)?;
            let first_packet = index == 0;
            let last_packet = index + 1 == packets.len();
            let starts = cur.flags & SOF != 0;
            let ends = cur.flags & EOF != 0;
            if cur.frame != frame
                || cur.flags & !(SOF | EOF | PICTURE) != 0
                || cur.block != block
                || cur.last_block != first.last_block
                || starts != starts_block
                || last_packet != (ends && block == cur.last_block)
                || cur.spi.wrapping_sub(expected_spi) & SPI_MASK > SPI_MASK / 2
                || (!starts && cur.spi != expected_spi)
            {
                return None;
            }
            if ends {
                block += 1;
            }
            starts_block = ends;
            expected_spi = cur.spi.wrapping_add(1) & SPI_MASK;
            let mut part = if first_packet {
                first_bytes
            } else {
                cur.payload.len()
            };
            if last_packet && codec == VideoCodec::Av1 {
                let skip = if first_packet { header.bytes } else { 0 };
                part = header.last_payload_bytes.checked_sub(skip)?;
                if part > cur.payload.len() - skip {
                    return None;
                }
            }
            if part == 0 || part > MAX_FRAME - length {
                return None;
            }
            length += part;
            if last_packet {
                last_payload = part;
                ltr = cur.ltr;
            }
        }
        Some(Self {
            codec,
            header,
            length,
            last_payload,
            last_spi: expected_spi.wrapping_sub(1) & SPI_MASK,
            ltr,
            key,
        })
    }
}

struct Frame {
    packets: Vec<Packet>,
    layout: Layout,
    sequence: u32,
    enqueue_us: u64,
    enqueued: std::time::Instant,
}

#[derive(Clone, Copy, Default)]
pub struct QueueStats {
    pub peak_frames: u32,
    pub queue_flushes: u32,
    pub stale_frames: u32,
    pub invalid_frames: u32,
}

#[derive(Default)]
struct Pending {
    frames: VecDeque<Frame>,
    spare_packets: Vec<Vec<Packet>>,
    stopped: bool,
    wake: bool,
    generation: u64,
    key_decoded: bool,
    stats: QueueStats,
}

impl Pending {
    fn stale(&self) -> bool {
        self.frames
            .front()
            .is_some_and(|frame| frame.enqueued.elapsed() >= MAX_DECODE_QUEUE_AGE)
    }

    fn shed_backlog(&mut self) {
        self.stats.queue_flushes = self.stats.queue_flushes.saturating_add(1);
        self.stats.stale_frames = self
            .stats
            .stale_frames
            .saturating_add(self.frames.len() as u32);
        self.reset();
    }

    fn recycle(&mut self, mut packets: Vec<Packet>) {
        packets.clear();
        if self.spare_packets.len() < QUEUE_LIMIT {
            self.spare_packets.push(packets);
        }
    }

    fn reset(&mut self) {
        while let Some(frame) = self.frames.pop_front() {
            self.recycle(frame.packets);
        }
        self.generation = self.generation.wrapping_add(1);
        self.key_decoded = false;
    }
}

pub(super) struct DecodeQueue {
    pending: Mutex<Pending>,
    available: Condvar,
    request_key: unsafe extern "C" fn(),
}

static ACTIVE: Mutex<Option<Arc<DecodeQueue>>> = Mutex::new(None);
#[cfg(feature = "windows-viewer")]
static FINAL_STATS: std::sync::LazyLock<Mutex<QueueStats>> =
    std::sync::LazyLock::new(|| Mutex::new(QueueStats::default()));

pub(super) fn current() -> Option<Arc<DecodeQueue>> {
    ACTIVE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .clone()
}

pub(super) fn wake() {
    if let Some(queue) = current() {
        queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .wake = true;
        queue.available.notify_one();
    }
}

pub(super) fn stop() {
    if let Some(queue) = current() {
        let mut pending = queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        pending.stopped = true;
        queue.available.notify_one();
    }
}

pub(super) fn detach() {
    let queue = ACTIVE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .take();
    #[cfg(feature = "windows-viewer")]
    {
        *FINAL_STATS
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = queue
            .as_ref()
            .map_or_else(QueueStats::default, |q| q.stats());
    }
    drop(queue);
}

#[cfg(feature = "windows-viewer")]
pub(super) fn final_stats() -> QueueStats {
    *FINAL_STATS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
}

impl DecodeQueue {
    pub(super) fn stats(&self) -> QueueStats {
        self.pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .stats
    }

    pub(super) fn wait(self: &Arc<Self>) -> Option<Unit> {
        self.wait_until(None)
    }

    #[cfg(target_os = "android")]
    pub(super) fn wait_up_to(self: &Arc<Self>, duration: std::time::Duration) -> Option<Unit> {
        self.wait_until(Some(std::time::Instant::now() + duration))
    }

    fn wait_until(self: &Arc<Self>, deadline: Option<std::time::Instant>) -> Option<Unit> {
        let mut pending = self
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        loop {
            let waiting = |state: &mut Pending| state.frames.is_empty() && !state.stopped && !state.wake;
            if let Some(deadline) = deadline {
                let left = deadline.saturating_duration_since(std::time::Instant::now());
                let (state, timeout) = self.available.wait_timeout_while(pending, left, waiting)
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                pending = state;
                if timeout.timed_out() {
                    return None;
                }
            } else {
                pending = self.available.wait_while(pending, waiting)
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
            }
            if pending.stopped || std::mem::take(&mut pending.wake) {
                return None;
            }
            if !pending.stale() {
                return Some(Unit {
                    frame: pending.frames.pop_front()?,
                    generation: pending.generation,
                    queue: Arc::clone(self),
                    accepted: false,
                });
            }
            pending.shed_backlog();
            drop(pending);
            unsafe { (self.request_key)() };
            pending = self
                .pending
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
        }
    }
}

pub(super) struct Unit {
    frame: Frame,
    generation: u64,
    queue: Arc<DecodeQueue>,
    accepted: bool,
}

impl Unit {
    pub(super) fn accept(&mut self) {
        self.accepted = true;
    }

    pub(super) fn sequence(&self) -> u32 {
        self.frame.sequence
    }

    #[cfg(target_os = "android")]
    pub(super) fn rtp_ticks(&self) -> u32 {
        self.frame.packets.first()
            .and_then(|packet| packet.bytes().get(4..8))
            .and_then(|bytes| bytes.try_into().ok())
            .map_or(0, u32::from_ne_bytes)
    }

    pub(super) fn length(&self) -> u32 {
        self.frame.layout.length as u32
    }

    pub(super) fn keyframe(&self) -> bool {
        self.frame.layout.key
    }

    pub(super) fn host_time_us(&self) -> u64 {
        u64::from(self.frame.layout.header.host_tenths_ms) * 100
    }

    pub(super) fn assembly_time_us(&self) -> u64 {
        self.frame
            .enqueue_us
            .saturating_sub(self.frame.packets[0].received_us)
    }

    #[cfg(feature = "windows-viewer")]
    pub(super) fn decode_queue_age_us(&self, submitted: std::time::Instant) -> u64 {
        submitted
            .saturating_duration_since(self.frame.enqueued)
            .as_micros() as u64
    }

    #[cfg(feature = "windows-viewer")]
    pub(super) fn arrival_age_us(&self, now: std::time::Instant) -> Option<u64> {
        let received = self.frame.packets[0].received_us;
        if received == 0 {
            return None;
        }
        let assembly = self.frame.enqueue_us.checked_sub(received)?;
        Some(assembly.saturating_add(now.duration_since(self.frame.enqueued).as_micros() as u64))
    }

    pub(super) fn assemble<'a>(&self, buffer: &'a mut Vec<u8>) -> Option<&'a [u8]> {
        let layout = &self.frame.layout;
        let capacity = layout.length + PADDING;
        buffer.clear();
        buffer.try_reserve(capacity).ok()?;
        let mut packets = self.frame.packets.iter().map(PacketView::parse);
        let first = packets.next()??.payload.get(layout.header.bytes..)?;
        if layout.codec == VideoCodec::Av1 {
            let length = if packets.len() == 0 {
                layout.last_payload
            } else {
                first.len()
            };
            buffer.extend_from_slice(first.get(..length)?);
        } else {
            for span in AnnexB::first(first, layout.codec)? {
                buffer.extend_from_slice(&first[span.range]);
            }
        }
        while let Some(packet) = packets.next() {
            let packet = packet?;
            let length = if packets.len() == 0 {
                layout.last_payload
            } else {
                packet.payload.len()
            };
            buffer.extend_from_slice(packet.payload.get(..length)?);
        }
        if buffer.len() != layout.length {
            return None;
        }
        buffer.resize(capacity, 0);
        Some(&buffer[..layout.length])
    }
}

impl Drop for Unit {
    fn drop(&mut self) {
        // Free the native packet storage outside the lock.
        let mut packets = std::mem::take(&mut self.frame.packets);
        packets.clear();
        let mut pending = self
            .queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if !pending.stopped && pending.generation == self.generation {
            if !self.accepted {
                pending.reset();
                unsafe { (self.queue.request_key)() };
            } else if self.keyframe() {
                pending.key_decoded = true;
            }
        }
        pending.recycle(packets);
    }
}

#[derive(Clone, Copy)]
enum Recovery {
    Key { request_on_frame: bool },
    Reference,
    Ready,
}

pub(super) struct Assembler {
    version: [i32; 3],
    codec: VideoCodec,
    sunshine: bool,
    rfi: bool,
    control: Control,
    queue: Arc<DecodeQueue>,
    generation: u64,
    recovery: Recovery,
    next: u32,
    start: u32,
    last_spi: u32,
    drops: u32,
}

impl Assembler {
    #[cfg(test)]
    pub(super) fn pop_ready(&self) -> Option<Unit> {
        let count = self
            .queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .frames
            .len();
        if count == 0 {
            return None;
        }
        self.queue.wait()
    }
    pub(super) fn new(
        version: [i32; 3],
        codec: VideoCodec,
        sunshine: bool,
        rfi: bool,
        control: Control,
    ) -> Self {
        Self {
            version,
            codec,
            sunshine,
            rfi,
            control,
            queue: Arc::new(DecodeQueue {
                pending: Mutex::new(Pending::default()),
                available: Condvar::new(),
                request_key: control.request_key,
            }),
            generation: 0,
            recovery: Recovery::Key {
                request_on_frame: false,
            },
            next: 1,
            start: 0,
            last_spi: SPI_MASK,
            drops: 0,
        }
    }

    pub(super) fn activate(&self) {
        *ACTIVE
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(Arc::clone(&self.queue));
    }

    fn check_generation(&mut self, pending: &Pending) {
        if self.generation != pending.generation {
            self.generation = pending.generation;
            self.recovery = Recovery::Key {
                request_on_frame: false,
            };
        }
    }

    fn drop_frame(&mut self, pending: &Pending, frame: u32, corrupt: bool) {
        self.drops += 1;
        let limit = self.drops >= DROP_LIMIT;
        if limit {
            self.drops = 0;
        }
        if !limit
            && self.rfi
            && pending.key_decoded
            && !matches!(self.recovery, Recovery::Key { .. })
        {
            self.recovery = Recovery::Reference;
            unsafe { (self.control.invalidate)(self.start, frame) };
        } else {
            if limit || corrupt {
                unsafe { (self.control.request_key)() };
            }
            self.recovery = Recovery::Key {
                request_on_frame: !(limit || corrupt),
            };
        }
    }

    pub(super) fn lost(&mut self, frame: u32) {
        if (frame.wrapping_sub(self.next) as i32) < 0 {
            return;
        }
        let queue = Arc::clone(&self.queue);
        let pending = queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if pending.stopped {
            return;
        }
        self.check_generation(&pending);
        self.drop_frame(&pending, frame, false);
        if matches!(self.recovery, Recovery::Reference) {
            // A speculative RFI is already in flight. Decode the replacement
            // starting with the next frame, as in the prior depacketizer.
            self.next = frame.wrapping_add(1);
        }
    }

    pub(super) fn submit(
        &mut self,
        frame: u32,
        packets: &mut Vec<Packet>,
        now: unsafe extern "C" fn() -> u64,
    ) {
        if (frame.wrapping_sub(self.next) as i32) < 0 {
            packets.clear();
            return;
        }
        let layout = Layout::inspect(
            self.codec,
            self.version,
            self.sunshine,
            frame,
            packets,
            self.last_spi,
        );
        let queue = Arc::clone(&self.queue);
        let mut pending = queue
            .pending
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        if pending.stopped {
            packets.clear();
            return;
        }
        self.check_generation(&pending);
        if frame != self.next && matches!(self.recovery, Recovery::Ready) {
            self.drop_frame(&pending, frame.wrapping_sub(1), false);
        }
        self.next = frame.wrapping_add(1);
        let Some(layout) = layout else {
            pending.stats.invalid_frames = pending.stats.invalid_frames.saturating_add(1);
            self.drop_frame(&pending, frame, true);
            packets.clear();
            return;
        };
        self.last_spi = layout.last_spi;
        if layout.key
            || (matches!(self.recovery, Recovery::Reference)
                && (self.version < [7, 1, 350] || matches!(layout.header.frame_type, 2 | 4 | 5)))
        {
            self.recovery = Recovery::Ready;
        }
        match self.recovery {
            Recovery::Ready => {}
            Recovery::Reference => {
                unsafe { (self.control.invalidate)(self.start, frame) };
                packets.clear();
                return;
            }
            Recovery::Key { request_on_frame } => {
                self.drops += 1;
                if request_on_frame || self.drops >= DROP_LIMIT {
                    self.drops = 0;
                    unsafe { (self.control.request_key)() };
                    self.recovery = Recovery::Key {
                        request_on_frame: false,
                    };
                }
                packets.clear();
                return;
            }
        }
        if pending.frames.len() >= QUEUE_LIMIT || pending.stale() {
            pending.shed_backlog();
            self.check_generation(&pending);
            if !layout.key {
                pending.stats.stale_frames = pending.stats.stale_frames.saturating_add(1);
                unsafe { (self.control.request_key)() };
                packets.clear();
                return;
            }
            self.recovery = Recovery::Ready;
        }
        let ltr = layout.ltr;
        if layout.key {
            unsafe { (self.control.saw_key)() };
        }
        let spare = pending.spare_packets.pop().unwrap_or_default();
        pending.frames.push_back(Frame {
            packets: std::mem::replace(packets, spare),
            layout,
            sequence: frame,
            enqueue_us: unsafe { now() },
            enqueued: std::time::Instant::now(),
        });
        pending.stats.peak_frames = pending.stats.peak_frames.max(pending.frames.len() as u32);
        self.start = self.next;
        self.drops = 0;
        unsafe { (self.control.received)(frame, ltr) };
        queue.available.notify_one();
    }
}
