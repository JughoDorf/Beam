use std::{
    collections::VecDeque,
    time::{Duration, Instant},
};

#[derive(Clone, Copy, Default)]
pub struct NetworkObservation {
    pub received: u64,
    pub lost: u64,
    pub observed_at: Option<Instant>,
    pub decode_us: u32,
    pub rtt_ms: u32,
    pub rtt_spread_ms: u32,
    pub video_jitter_us: u32,
    pub max_reorder_wait_ms: u32,
    pub packets_expected: u64,
    pub packets_missing: u64,
    pub packets_recovered: u64,
    pub poor: bool,
}

#[derive(Default, serde::Serialize)]
pub struct Report {
    pub samples: u32,
    pub budget_kbps: u32,
    pub encoder_kbps: u32,
    pub active: bool,
    pub target_kbps: Option<u32>,
    pub output_kbps: u32,
    pub fec_percent: Option<u32>,
    pub fps_limit: u32,
    pub stale_video_frames: Option<u64>,
    pub budget_reductions: u32,
    pub budget_increases: u32,
    pub host_input_queue: Option<QueueLatency>,
    pub changes: VecDeque<AdaptationChange>,
}

#[derive(serde::Serialize)]
pub struct QueueLatency {
    pub p95_ms: u16,
    pub samples: u64,
    pub capped: bool,
}

#[derive(serde::Serialize)]
pub struct AdaptationChange {
    pub at_ms: u64,
    pub budget_kbps: u32,
    pub target_kbps: Option<u32>,
    pub applied_kbps: u32,
    pub fps_limit: u32,
    pub fec_percent: Option<u32>,
    pub rtt_ms: u32,
    pub rtt_spread_ms: u32,
    pub video_jitter_us: u32,
}

pub fn report_query(
    sample: NetworkObservation,
    previous: NetworkObservation,
    epoch: &str,
    now: Instant,
) -> Option<String> {
    let at = sample.observed_at?;
    let fresh = now.saturating_duration_since(at) < Duration::from_secs(3);
    let received = sample.received.saturating_sub(previous.received);
    let lost = sample.lost.saturating_sub(previous.lost);
    (fresh && received + lost != 0 && !epoch.is_empty()).then(|| {
        let packets = sample.packets_expected.saturating_sub(previous.packets_expected).min(1_000_000);
        let missing = sample.packets_missing.saturating_sub(previous.packets_missing).min(packets);
        format!(
            "epoch={epoch}&rtt={}&frames={}&lost={}&decode_us={}&poor={}&spread={}&packets={packets}&missing={missing}",
            sample.rtt_ms,
            received.min(100_000),
            lost.min(100_000),
            sample.decode_us,
            u8::from(sample.poor),
            sample.rtt_spread_ms.max(sample.video_jitter_us.div_ceil(1000)),
        )
    })
}
