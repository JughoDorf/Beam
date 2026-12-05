use std::{
    mem::size_of,
    time::{Duration, Instant},
};

use windows_sys::Win32::{
    Foundation::FILETIME,
    System::{
        ProcessStatus::{K32GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS},
        Threading::{GetCurrentProcess, GetProcessTimes},
    },
};

pub use beam_netcore::latency::{Histogram, Percentile};

#[derive(Clone, Copy)]
pub(crate) struct FrameTiming {
    pub host_us: u64,
    pub assembly_us: u64,
    pub decode_queue_us: u64,
    pub arrival_age_us: Option<u64>,
    pub decoded_at: Instant,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct ProcessUsage {
    pub cpu_percent: Option<f64>,
    pub working_set_bytes: Option<u64>,
    pub peak_working_set_bytes: Option<u64>,
}

pub(crate) struct ProcessSampler {
    start: Instant,
    last: Option<(Instant, u64)>,
    baseline: Option<u64>,
    processors: f64,
}

impl ProcessSampler {
    pub(crate) fn new() -> Self {
        let now = Instant::now();
        let cpu = cpu_ticks();
        Self {
            start: now,
            last: cpu.map(|ticks| (now, ticks)),
            baseline: cpu,
            processors: std::thread::available_parallelism().map_or(1, |n| n.get()) as f64,
        }
    }

    pub(crate) fn sample(&mut self, average: bool) -> ProcessUsage {
        let now = Instant::now();
        let current = cpu_ticks();
        let from = if average {
            self.baseline.map(|ticks| (self.start, ticks))
        } else {
            self.last
        };
        let cpu_percent = current.zip(from).and_then(|(ticks, (time, before))| {
            let elapsed = now.duration_since(time);
            (elapsed >= Duration::from_millis(100)).then(|| {
                (ticks.saturating_sub(before) as f64 * 0.000_01)
                    / elapsed.as_secs_f64()
                    / self.processors
            })
        });
        self.last = current.map(|ticks| (now, ticks));
        let mut memory = PROCESS_MEMORY_COUNTERS::default();
        let size = size_of::<PROCESS_MEMORY_COUNTERS>() as u32;
        memory.cb = size;
        let available =
            unsafe { K32GetProcessMemoryInfo(GetCurrentProcess(), &mut memory, size) } != 0;
        ProcessUsage {
            cpu_percent,
            working_set_bytes: available.then_some(memory.WorkingSetSize as u64),
            peak_working_set_bytes: available.then_some(memory.PeakWorkingSetSize as u64),
        }
    }
}

fn cpu_ticks() -> Option<u64> {
    let (mut created, mut exited, mut kernel, mut user) = (
        FILETIME::default(),
        FILETIME::default(),
        FILETIME::default(),
        FILETIME::default(),
    );
    let ticks =
        |value: FILETIME| (u64::from(value.dwHighDateTime) << 32) | u64::from(value.dwLowDateTime);
    (unsafe {
        GetProcessTimes(
            GetCurrentProcess(),
            &mut created,
            &mut exited,
            &mut kernel,
            &mut user,
        )
    } != 0)
        .then(|| ticks(kernel).saturating_add(ticks(user)))
}

#[derive(Default)]
pub(crate) struct DisplayTiming {
    client: Histogram,
    estimate: Histogram,
    host: Histogram,
    assembly: Histogram,
    pre_decode: Histogram,
    display: Histogram,
}

impl DisplayTiming {
    pub(crate) fn record(&mut self, frame: FrameTiming, now: Instant, rtt_ms: Option<u32>) {
        let display_us = now.duration_since(frame.decoded_at).as_micros() as u64;
        self.display.record(display_us);
        self.pre_decode.record(frame.decode_queue_us);
        if frame.host_us > 0 {
            self.host.record(frame.host_us);
        }
        let Some(age) = frame.arrival_age_us else {
            return;
        };
        self.assembly.record(frame.assembly_us);
        let client_us = age.saturating_add(display_us);
        self.client.record(client_us);
        if let Some(rtt) = rtt_ms
            && frame.host_us != 0
        {
            self.estimate.record(
                frame
                    .host_us
                    .saturating_add(client_us)
                    .saturating_add(u64::from(rtt) * 500),
            );
        }
    }

    pub(crate) fn report(&self, worker: WorkerTelemetry) -> SessionTelemetry {
        SessionTelemetry {
            decode_p95: worker.decode_p95,
            rtt_p95: worker.rtt_p95,
            packet_to_present_p95: self.client.p95(),
            estimated_e2e_p95: self.estimate.p95(),
            host_processing_p95: self.host.p95(),
            video_assembly_p95: self.assembly.p95(),
            decode_submission_p95: self.pre_decode.p95(),
            decode_to_present_p95: self.display.p95(),
            usage: worker.usage,
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub(crate) struct WorkerTelemetry {
    pub decode_p95: Option<Percentile>,
    pub rtt_p95: Option<Percentile>,
    pub usage: ProcessUsage,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct SessionTelemetry {
    pub decode_p95: Option<Percentile>,
    pub rtt_p95: Option<Percentile>,
    pub packet_to_present_p95: Option<Percentile>,
    pub estimated_e2e_p95: Option<Percentile>,
    pub host_processing_p95: Option<Percentile>,
    pub video_assembly_p95: Option<Percentile>,
    pub decode_submission_p95: Option<Percentile>,
    pub decode_to_present_p95: Option<Percentile>,
    pub usage: ProcessUsage,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn estimates_only_complete_frame_paths_and_reports_the_histogram_ceiling() {
        let now = Instant::now();
        let frame = FrameTiming {
            host_us: 4_000,
            assembly_us: 2_000,
            decode_queue_us: 3_000,
            arrival_age_us: Some(12_000),
            decoded_at: now,
        };
        let mut timing = DisplayTiming::default();
        timing.record(frame, now + Duration::from_millis(4), None);
        assert_eq!(timing.client.p95().unwrap().ms, 16);
        assert!(timing.estimate.p95().is_none());
        timing.record(frame, now + Duration::from_millis(4), Some(10));
        assert_eq!(timing.estimate.p95().unwrap().ms, 25);
        timing.record(frame, now + Duration::from_secs(2), Some(10));
        assert!(timing.estimate.p95().unwrap().capped);
    }
}
