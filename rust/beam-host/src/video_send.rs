use crate::{
    pacing::{FrameSpread, VideoPacer},
    udp_send::{DatagramBatch, Payload, beam_udp_send},
    video_cipher::{VideoCipher, VideoPrefix, encrypt_batch},
    video_packets::VideoBuffer,
};
use std::{slice, time::Instant};
use windows_sys::Win32::Networking::WinSock::{SOCKADDR_INET, SOCKET};

#[repr(C)]
pub struct FrameSpec {
    index: u32,
    sequence: u32,
    timestamp: u32,
    stride: u32,
    fec_percentage: u32,
    min_parity: u32,
    pacing_kbps: u32,
    pacing_fps: u32,
    latency: u16,
    frame_type: u8,
    has_timestamp: bool,
    measure: bool,
}

#[repr(u32)]
#[derive(Default)]
enum SendStatus {
    #[default]
    PacketizationFailed = 0,
    EncryptionFailed = 1,
    Complete = 2,
}

#[repr(C)]
#[derive(Default)]
pub struct FrameReport {
    bytes: usize,
    requested_blocks: usize,
    fec_max_ns: u64,
    send_max_ns: u64,
    blocks: u32,
    packets: u32,
    failed_packets: u32,
    timestamp: u32,
    last_fec_percentage: u32,
    timer_error: u32,
    socket_error: i32,
    status: SendStatus,
}

pub struct VideoSender {
    storage: VideoBuffer,
    pacer: VideoPacer,
}

fn rtp_ticks(nanos: u64) -> u32 {
    // 90 kHz equals 9 ticks per 100,000 ns. Round ties to even as in chrono::round.
    let scaled = u128::from(nanos) * 9;
    let whole = scaled / 100_000;
    let remainder = scaled % 100_000;
    (whole + u128::from(remainder > 50_000 || (remainder == 50_000 && whole % 2 != 0))) as u32
}

fn send_batch(
    mut batch: DatagramBatch,
    report: &mut FrameReport,
    mut send: impl FnMut(&DatagramBatch) -> i32,
) {
    report.packets += batch.count as u32;
    let error = send(&batch);
    if error == 0 {
        return;
    }
    let end = batch.offset + batch.count;
    if batch.count > 1 {
        batch.count = 1;
        for offset in batch.offset..end {
            batch.offset = offset;
            let error = send(&batch);
            if error != 0 {
                report.socket_error = error;
                report.failed_packets += 1;
            }
        }
    } else {
        report.socket_error = error;
        report.failed_packets += 1;
    }
}

impl VideoSender {
    fn send(
        &mut self,
        payload: &[u8],
        spec: &FrameSpec,
        mut cipher: Option<&mut VideoCipher>,
        mut send_datagrams: impl FnMut(&DatagramBatch) -> i32,
    ) -> FrameReport {
        let mut report = FrameReport::default();
        let stride = spec.stride as usize;
        let Some(frame) = self.storage.pack(
            payload,
            stride,
            spec.frame_type,
            spec.latency,
            spec.fec_percentage as usize,
            spec.min_parity as usize,
            cipher.is_some(),
        ) else {
            return report;
        };
        report.bytes = frame.bytes;
        report.blocks = frame.blocks as u32;
        report.requested_blocks = frame.requested_blocks;
        report.timestamp = if spec.has_timestamp {
            spec.timestamp
        } else {
            rtp_ticks(self.pacer.previous_deadline_ns())
        };
        let prefix_size = if cipher.is_some() {
            size_of::<VideoPrefix>()
        } else {
            0
        };
        // Keep the entire batch, including encryption overhead, under 64 KiB.
        let max_batch_size = (((64 * 1024) - 1) / (stride + prefix_size)).clamp(1, 64);
        let spread = if spec.pacing_kbps > 0 && self.pacer.can_spread() {
            self.storage.packet_count().and_then(|packets| {
                FrameSpread::new(
                    packets,
                    stride + prefix_size,
                    spec.pacing_kbps,
                    spec.pacing_fps,
                )
            })
        } else {
            None
        };
        let batch_size = spread
            .as_ref()
            .map_or(max_batch_size, |pace| max_batch_size.min(pace.batch_size()));
        self.pacer.begin(stride);

        for index in 0..frame.blocks {
            let fec_start = spec.measure.then(Instant::now);
            let sequence = spec.sequence.wrapping_add(report.packets);
            let Some(block) = self
                .storage
                .block(index, spec.index, sequence, report.timestamp)
            else {
                return report;
            };
            if let Some(start) = fec_start {
                report.fec_max_ns = report.fec_max_ns.max(start.elapsed().as_nanos() as u64);
            }
            report.last_fec_percentage = block.percentage as u32;
            let payloads = [
                Payload {
                    buffer: block.data,
                    size: block.data_bytes,
                },
                Payload {
                    buffer: block.parity,
                    size: block.parity_bytes,
                },
            ];
            for offset in (0..block.count).step_by(batch_size) {
                let count = batch_size.min(block.count - offset);
                if let Some(cipher) = cipher.as_deref_mut() {
                    // All packet and prefix storage belongs to this block, which is
                    // alive until every batch has returned from the synchronous send.
                    if !unsafe {
                        encrypt_batch(
                            cipher,
                            block.packets.add(offset),
                            count,
                            stride,
                            block.prefixes.cast::<VideoPrefix>().add(offset),
                            spec.index,
                        )
                    } {
                        self.pacer.end_block();
                        report.status = SendStatus::EncryptionFailed;
                        return report;
                    }
                }
                let error = self.pacer.wait_batch(count, spread.as_ref());
                if error != 0 {
                    report.timer_error = error;
                }
                let batch = DatagramBatch {
                    headers: block.prefixes,
                    header_size: prefix_size,
                    payloads: payloads.as_ptr(),
                    payload_count: payloads.len(),
                    payload_size: stride,
                    offset,
                    count,
                };
                let send_start = spec.measure.then(Instant::now);
                send_batch(batch, &mut report, &mut send_datagrams);
                if let Some(start) = send_start {
                    report.send_max_ns = report.send_max_ns.max(start.elapsed().as_nanos() as u64);
                }
            }
            self.pacer.end_block();
        }
        report.status = SendStatus::Complete;
        report
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_video_sender_create() -> *mut VideoSender {
    Box::into_raw(Box::new(VideoSender {
        storage: VideoBuffer::default(),
        pacer: VideoPacer::new(),
    }))
}

/// # Safety
/// `sender` must be an unconsumed handle from `beam_video_sender_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_video_sender_free(sender: *mut VideoSender) {
    drop(unsafe { Box::from_raw(sender) });
}

/// # Safety
/// Nonempty payload must be readable for `length` bytes. `cipher`, if nonnull,
/// must be live and exclusively borrowed. `target` and `source` must be valid
/// and `socket` must remain open for synchronous `WSASendMsg` calls.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_video_send_frame(
    sender: &mut VideoSender,
    cipher: *mut VideoCipher,
    socket: SOCKET,
    target: *mut SOCKADDR_INET,
    source: *const SOCKADDR_INET,
    payload: *const u8,
    length: usize,
    spec: &FrameSpec,
    report: &mut FrameReport,
) {
    *report = FrameReport::default();
    if length > isize::MAX as usize || (length != 0 && payload.is_null()) {
        return;
    }
    let payload = if length == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(payload, length) }
    };
    *report = sender.send(payload, spec, unsafe { cipher.as_mut() }, |batch| unsafe {
        beam_udp_send(socket, target, source, batch)
    });
}

const _: () = assert!(size_of::<FrameSpec>() == 40 && size_of::<FrameReport>() == 64);

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    #[test]
    fn fallback_retries_only_a_failed_segmented_send() {
        let mut report = FrameReport::default();
        let mut calls = Vec::new();
        let batch = DatagramBatch {
            headers: ptr::null(),
            header_size: 0,
            payloads: ptr::null(),
            payload_count: 0,
            payload_size: 1200,
            offset: 8,
            count: 3,
        };
        send_batch(batch, &mut report, |batch| {
            calls.push((batch.offset, batch.count));
            if batch.count == 3 || batch.offset == 9 {
                10040
            } else {
                0
            }
        });
        assert_eq!(calls, [(8, 3), (8, 1), (9, 1), (10, 1)]);
        assert_eq!(
            (report.packets, report.failed_packets, report.socket_error),
            (3, 1, 10040)
        );
    }

    #[test]
    fn rounds_rtp_timestamp_and_rolls_over() {
        assert_eq!(rtp_ticks(50_000), 4);
        assert_eq!(rtp_ticks(150_000), 14);
        assert_eq!(rtp_ticks(1_000_000_000), 90_000);
        assert_eq!(rtp_ticks((u64::from(u32::MAX) + 1) * 100_000 / 9), 0);
    }
}
