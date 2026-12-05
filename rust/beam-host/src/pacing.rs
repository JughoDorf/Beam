use std::{
    ptr::{self, NonNull},
    time::Instant,
};
use windows_sys::Win32::{
    Foundation::{CloseHandle, GetLastError, WAIT_FAILED, WAIT_OBJECT_0},
    System::Threading::{
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, CreateWaitableTimerExW, SYNCHRONIZATION_SYNCHRONIZE,
        SetWaitableTimer, TIMER_MODIFY_STATE, WaitForSingleObject,
    },
};

const NS_PER_MS: u64 = 1_000_000;
const BYTES_PER_MS: u64 = 100_000; // 80% of 1 Gbit/s.
const WAIT_LIMIT_MS: u32 = 5_000;

pub(crate) struct FrameSpread {
    packets: usize,
    duration_ns: u64,
}

impl FrameSpread {
    pub(crate) fn new(
        packets: usize,
        bytes_per_packet: usize,
        kbps: u32,
        fps: u32,
    ) -> Option<Self> {
        if packets < 4 || kbps == 0 || fps == 0 {
            return None;
        }
        let half_wire_time_ns =
            packets as u64 * bytes_per_packet as u64 * 4 * NS_PER_MS / u64::from(kbps);
        let duration_ns = half_wire_time_ns
            .min(1_000_000_000 / u64::from(fps) / 3)
            .min(12 * NS_PER_MS);
        (duration_ns >= NS_PER_MS).then_some(Self {
            packets,
            duration_ns,
        })
    }

    pub(crate) fn batch_size(&self) -> usize {
        self.packets.div_ceil(6)
    }

    fn offset_ns(&self, sent: u64) -> u64 {
        let last = (self.packets - 1) as u64;
        self.duration_ns * sent.min(last) / last
    }
}

#[derive(Default)]
struct Schedule {
    start_ns: u64,
    next_ns: u64,
    sent: u64,
    group_sent: u64,
    packets_per_ms: u64,
}

impl Schedule {
    fn begin(&mut self, now_ns: u64, packet_size: u64) {
        self.start_ns = self.next_ns.max(now_ns);
        self.sent = 0;
        self.group_sent = 0;
        self.packets_per_ms = (BYTES_PER_MS / packet_size.max(1)).max(1);
    }

    fn next_deadline(&self) -> u64 {
        self.start_ns + NS_PER_MS * self.sent / self.packets_per_ms
    }

    fn batch(&mut self, count: u64) -> u64 {
        let deadline = if self.group_sent >= self.packets_per_ms || self.sent == 0 {
            self.group_sent = 0;
            self.next_deadline()
        } else {
            0
        };
        self.group_sent += count;
        self.sent += count;
        deadline
    }

    fn end_block(&mut self) -> u64 {
        self.next_ns = self.next_deadline();
        self.next_ns
    }
}

struct WaitTimer {
    handle: NonNull<std::ffi::c_void>,
    precise: bool,
}

impl WaitTimer {
    fn open() -> Option<Self> {
        let open = |flags| unsafe {
            NonNull::new(CreateWaitableTimerExW(
                ptr::null(),
                ptr::null(),
                flags,
                TIMER_MODIFY_STATE | SYNCHRONIZATION_SYNCHRONIZE,
            ))
        };
        if let Some(handle) = open(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION) {
            return Some(Self {
                handle,
                precise: true,
            });
        }
        open(0).map(|handle| Self {
            handle,
            precise: false,
        })
    }

    fn wait(&self, nanos: u64) -> u32 {
        if nanos == 0 || nanos > u64::from(WAIT_LIMIT_MS) * NS_PER_MS {
            return 0;
        }
        let ticks = -(nanos.div_ceil(100) as i64);
        unsafe {
            if SetWaitableTimer(self.handle.as_ptr(), &ticks, 0, None, ptr::null(), 0) == 0 {
                return GetLastError();
            }
            // Allow normal scheduler delay while keeping a failed timer from
            // blocking the shared broadcast thread indefinitely.
            let timeout = nanos.div_ceil(NS_PER_MS) as u32 + 100;
            match WaitForSingleObject(self.handle.as_ptr(), timeout) {
                WAIT_OBJECT_0 => 0,
                WAIT_FAILED => GetLastError(),
                status => status,
            }
        }
    }
}

impl Drop for WaitTimer {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.handle.as_ptr()) };
    }
}

pub(crate) struct VideoPacer {
    epoch: Instant,
    schedule: Schedule,
    timer: Option<WaitTimer>,
    open_error: u32,
}

impl VideoPacer {
    pub(crate) fn new() -> Self {
        let timer = WaitTimer::open();
        let open_error = if timer.is_none() {
            unsafe { GetLastError() }
        } else {
            0
        };
        Self {
            epoch: Instant::now(),
            schedule: Schedule::default(),
            timer,
            open_error,
        }
    }

    pub(crate) fn begin(&mut self, packet_size: usize) {
        self.schedule
            .begin(self.epoch.elapsed().as_nanos() as u64, packet_size as u64);
    }

    pub(crate) fn previous_deadline_ns(&self) -> u64 {
        self.schedule.next_ns
    }

    pub(crate) fn can_spread(&self) -> bool {
        self.timer.as_ref().is_some_and(|timer| timer.precise)
    }

    pub(crate) fn wait_batch(&mut self, count: usize, spread: Option<&FrameSpread>) -> u32 {
        let sent = self.schedule.sent;
        let mut deadline = self.schedule.batch(count as u64);
        if let Some(spread) = spread {
            deadline = deadline.max(self.schedule.start_ns + spread.offset_ns(sent));
        }
        let Some(timer) = &self.timer else {
            return std::mem::take(&mut self.open_error);
        };
        if deadline == 0 {
            return 0;
        }
        let remaining = deadline.saturating_sub(self.epoch.elapsed().as_nanos() as u64);
        let error = timer.wait(remaining);
        if error != 0 {
            self.timer = None;
        }
        error
    }

    pub(crate) fn end_block(&mut self) {
        self.schedule.end_block();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn constrained_frames_have_small_groups_and_a_bounded_delay() {
        let spread = FrameSpread::new(37, 1328, 4000, 30).unwrap();
        let starts: Vec<_> = (0..37)
            .step_by(spread.batch_size())
            .map(|packets| spread.offset_ns(packets as u64))
            .collect();
        assert_eq!(starts.len(), 6);
        assert_eq!(starts[0], 0);
        assert!(starts.windows(2).all(|pair| pair[0] < pair[1]));
        assert!(starts[5] > 8 * NS_PER_MS && starts[5] < 12 * NS_PER_MS);

        assert!(FrameSpread::new(3, 1328, 2000, 30).is_none());
        assert!(FrameSpread::new(37, 1328, 0, 30).is_none());
        let fast = FrameSpread::new(37, 1328, 4000, 120).unwrap();
        assert!(fast.offset_ns(36) < 3 * NS_PER_MS);
    }

    #[test]
    fn pacing_matches_previous_batch_deadlines_across_blocks_and_frames() {
        let mut schedule = Schedule::default();
        let mut previous = 0;
        for (now, packet) in [
            (10_000, 1312),
            (10_001, 1408),
            (8_000_000, 128),
            (9_000_000, 64_000),
        ] {
            let start = now.max(previous);
            let limit = 100_000 / packet;
            let (mut sent, mut group) = (0, 0);
            schedule.begin(now, packet);
            for block in [[45, 45, 1], [45, 45, 21]] {
                for count in block {
                    let expected = if group >= limit || sent == 0 {
                        group = 0;
                        start + 1_000_000 * sent / limit
                    } else {
                        0
                    };
                    assert_eq!(schedule.batch(count), expected);
                    group += count;
                    sent += count;
                }
                previous = start + 1_000_000 * sent / limit;
                assert_eq!(schedule.end_block(), previous);
            }
        }
    }

    #[test]
    fn windows_timer_completes_a_relative_wait() {
        let timer = WaitTimer::open().expect("Windows waitable timer");
        let start = std::time::Instant::now();
        assert_eq!(timer.wait(2_000_000), 0);
        assert!(start.elapsed() >= std::time::Duration::from_millis(1));
    }
}
