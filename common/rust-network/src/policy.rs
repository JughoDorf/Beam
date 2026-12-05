//! The Beam bitrate controller. Time is provided by the stream owner.

const EMERGENCY_FLOOR_KBPS: i32 = 1_000;
use crate::path::Signal;

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Sample {
    pub(crate) rtt_ms: i32,
    pub(crate) received_frames: i32,
    pub(crate) lost_frames: i32,
    pub(crate) decode_us: i32,
    pub(crate) poor: u32,
}

#[derive(Default)]
pub(crate) struct Controller {
    ceiling: i32,
    floor: i32,
    current: i32,
    fps: i32,
    quality_guard: bool,
    pending_received: i32,
    pending_lost: i32,
    rtt_window: [i32; 12],
    rtt_bucket: Option<u64>,
    base_rtt: i32,
    start: Option<u64>,
    last_sample: u64,
    warm_until: u64,
    last_change: Option<u64>,
    bad: u32,
    severe: u32,
    narrow_loss: u32,
    good: u64,
    probe: Option<Probe>,
    failures: u32,
    confirmed_probes: u32,
    hold_until: u64,
    path: Signal,
}

struct Probe {
    safe: i32,
    good: u64,
}

impl Controller {
    pub(crate) fn new(ceiling_kbps: i32, fps: i32, quality_guard: bool) -> Self {
        Self::with_start(ceiling_kbps, fps, quality_guard, ceiling_kbps)
    }

    pub(crate) fn with_start(
        ceiling_kbps: i32,
        fps: i32,
        quality_guard: bool,
        initial_kbps: i32,
    ) -> Self {
        let ceiling = if ceiling_kbps > 0 {
            ceiling_kbps.min(1_000_000)
        } else {
            1_000
        };
        Self {
            ceiling,
            floor: ceiling.min(2_000),
            current: if initial_kbps > 0 {
                initial_kbps.min(ceiling)
            } else {
                ceiling
            },
            fps: fps.max(1),
            quality_guard,
            ..Self::default()
        }
    }

    pub(crate) fn at_floor(&self) -> bool {
        self.current <= self.floor
    }

    pub(crate) fn observe_path(&mut self, signal: Signal) {
        self.path = signal;
    }

    pub(crate) fn current(&self) -> i32 {
        self.current
    }

    pub(crate) fn probing(&self) -> bool {
        self.probe.is_some()
    }

    pub(crate) fn at_minimum_budget(&self) -> bool {
        self.current <= EMERGENCY_FLOOR_KBPS
    }

    pub(crate) fn update(
        &mut self,
        mut sample: Sample,
        now: u64,
        allow_recovery: bool,
        fps_limit: i32,
    ) -> i32 {
        // Same bounds as the server's authenticated feedback handler.
        sample.rtt_ms = sample.rtt_ms.clamp(0, 10_000);
        sample.received_frames = sample.received_frames.clamp(0, 100_000);
        sample.lost_frames = sample.lost_frames.clamp(0, 100_000);
        sample.decode_us = sample.decode_us.clamp(0, 1_000_000);

        let elapsed = if self.start.is_some() {
            if now <= self.last_sample {
                return self.current;
            }
            let elapsed = now - self.last_sample;
            let minimum_interval = if self.path.missing_permille.is_some() {
                500
            } else {
                750
            };
            if elapsed < minimum_interval {
                self.pending_received =
                    (self.pending_received + sample.received_frames).min(1_000_000);
                self.pending_lost = (self.pending_lost + sample.lost_frames).min(1_000_000);
                return self.current;
            }
            elapsed
        } else {
            0
        };

        if elapsed <= 6_000 {
            sample.received_frames += self.pending_received;
            sample.lost_frames += self.pending_lost;
        }
        self.pending_received = 0;
        self.pending_lost = 0;
        let start = *self.start.get_or_insert(now);
        self.last_sample = now;
        if elapsed > 6_000 {
            self.cancel_probe(now);
            self.bad = 0;
            self.severe = 0;
            self.narrow_loss = 0;
            self.good = 0;
            self.warm_until = now.saturating_add(3_000);
        }

        self.observe_rtt(sample.rtt_ms, now, elapsed > 6_000);
        let total = sample.received_frames + sample.lost_frames;
        let mut evidence = self.fps.min(20);
        if self.path.missing_permille.is_some() {
            evidence = (self.fps / 2).clamp(4, 20);
        }
        if fps_limit > 0 {
            // A capped stream can report as little as 750 ms of frames.
            evidence = evidence.min((fps_limit * 3 / 4).max(1));
        }
        if total < evidence.min(8) {
            self.cancel_probe(now);
            self.bad = 0;
            self.severe = 0;
            self.narrow_loss = 0;
            self.good = 0;
            return self.current;
        }
        let loss = total >= evidence && sample.lost_frames * 100 >= total * 2;
        let severe_loss = total >= evidence && sample.lost_frames * 100 >= total * 8;
        let blackout = total >= evidence && sample.lost_frames * 100 >= total * 90;
        let inflated =
            self.base_rtt > 0 && sample.rtt_ms > self.base_rtt + (self.base_rtt / 2).max(15);
        let path_pressure =
            self.base_rtt > 0 && sample.rtt_ms > self.base_rtt + (self.base_rtt / 8).max(5);
        let jitter = path_pressure && self.path.spread_ms >= (self.base_rtt / 4).max(12);
        let packet_pressure =
            path_pressure && self.path.missing_permille.is_some_and(|loss| loss >= 35);
        let critical_path = total >= evidence
            && inflated
            && (self.path.spread_ms >= 24
                || self.path.missing_permille.is_some_and(|loss| loss >= 100));
        self.severe = if severe_loss {
            (self.severe + 1).min(2)
        } else {
            0
        };
        // Persistent high loss can overwhelm a new stream before ordinary startup
        // filtering finishes. Require consecutive severe samples and at least 30%
        // actual frame loss in the current interval for the faster cadence.
        let sustained_heavy_loss = self.severe >= 2 && sample.lost_frames * 10 >= total * 3;
        if !blackout
            && !critical_path
            && !sustained_heavy_loss
            && (now - start < 4_000 || now < self.warm_until)
        {
            return self.current;
        }
        let slow_decode = sample.decode_us > 1_000_000 / self.fps + 2_000;
        // Lower the normal floor only on two fresh loss reports after the
        // encoder has had time to apply the low budget. RTT, decoder load,
        // and isolated recovery traffic cannot start an emergency cut.
        let min_fps = self.fps.min(15);
        let cadence_exhausted = fps_limit == min_fps || (fps_limit == 0 && self.fps <= min_fps);
        let narrow_overload = cadence_exhausted
            && self.current <= self.floor
            && self.current > EMERGENCY_FLOOR_KBPS
            && severe_loss
            && !slow_decode
            && (self.current < self.floor || sample.lost_frames * 5 >= total)
            && self.last_change.is_none_or(|last| now - last >= 2_000);
        self.narrow_loss = if narrow_overload {
            (self.narrow_loss + 1).min(2)
        } else {
            0
        };
        let emergency_cut = self.narrow_loss == 2;
        let warned_loss =
            !self.quality_guard && sample.poor != 0 && sample.lost_frames > 0 && !slow_decode;
        if loss || warned_loss || inflated || jitter || packet_pressure {
            self.good = 0;
            if let Some(probe) = &mut self.probe {
                probe.good = 0;
            }
            self.bad += 1;
            let failed_probe = self.probe.is_some() && (severe_loss || self.bad >= 2);
            let cut_interval = if emergency_cut {
                2_000
            } else if blackout {
                1_000
            } else if sustained_heavy_loss || critical_path {
                2_000
            } else {
                4_000
            };
            let can_cut = self
                .last_change
                .is_none_or(|last| now - last >= cut_interval);
            if (severe_loss || critical_path || self.bad >= 2) && (failed_probe || can_cut) {
                let deep_backoff = (loss || warned_loss || critical_path)
                    && (!self.quality_guard || inflated || self.severe >= 2 || blackout);
                let minimum = if emergency_cut {
                    EMERGENCY_FLOOR_KBPS
                } else if deep_backoff {
                    self.floor
                } else {
                    self.floor.max(self.ceiling * 65 / 100)
                };
                let factor = if emergency_cut {
                    70
                } else if blackout {
                    50
                } else if severe_loss || critical_path {
                    70
                } else {
                    80
                };
                let mut next = minimum.max(self.current * factor / 100);
                if failed_probe {
                    if let Some(probe) = self.probe.take() {
                        next = next.min(probe.safe);
                    }
                    self.confirmed_probes = 0;
                    self.failures = (self.failures + 1).min(3);
                    self.hold_until = now.saturating_add(15_000 << (self.failures - 1));
                }
                if next < self.current {
                    self.change(next, now);
                }
                self.bad = 0;
            }
        } else {
            self.recover(
                sample.lost_frames,
                now,
                elapsed,
                slow_decode,
                allow_recovery,
                fps_limit == 0,
            );
        }
        self.current
    }

    fn recover(
        &mut self,
        lost: i32,
        now: u64,
        elapsed: u64,
        slow_decode: bool,
        allow_recovery: bool,
        chain_probes: bool,
    ) {
        self.bad = 0;
        if slow_decode || !allow_recovery {
            self.cancel_probe(now);
        }
        if slow_decode {
            self.good = 0;
            return;
        }
        let credited = elapsed.min(2_500);
        self.good = (self.good + credited).min(60_000);
        if let Some(probe) = &mut self.probe {
            probe.good = if !self.quality_guard && lost > 0 {
                0
            } else {
                probe.good + credited
            };
            if probe.good < 3_000 {
                if self.last_change.is_some_and(|last| now - last >= 10_000) {
                    self.cancel_probe(now);
                }
                return;
            }
            self.probe = None;
            self.confirmed_probes = (self.confirmed_probes + 1).min(2);
            if self.confirmed_probes >= 2 {
                self.failures = 0;
            }
            if self.current == self.ceiling {
                self.failures = 0;
                self.confirmed_probes = 0;
                return;
            }
            if !chain_probes {
                return;
            }
        }
        let narrow = self.current < self.floor;
        if allow_recovery
            && self.good >= if narrow { 8_000 } else { 15_000 }
            && now >= self.hold_until
            && self.last_change.is_none_or(|last| now - last >= 3_000)
            && self.current < self.ceiling
        {
            // A deeply reduced budget signals a narrow link even before the
            // first failed probe. Smaller steps leave room for IDR and FEC bursts.
            let divisor = if self.failures > 0 || self.current <= self.ceiling / 2 {
                10
            } else {
                5
            };
            let step = if narrow {
                (self.current / 10).clamp(100, 200)
            } else {
                (self.ceiling / 10)
                    .max(500)
                    .min((self.current / divisor).max(500))
            };
            self.probe = Some(Probe {
                safe: self.current,
                good: 0,
            });
            self.change(self.ceiling.min(self.current + step), now);
        }
    }

    fn observe_rtt(&mut self, rtt: i32, now: u64, stale: bool) {
        let bucket = now / 5_000;
        let window = self.rtt_window.len() as u64;
        match self.rtt_bucket {
            Some(previous) if !stale && bucket - previous < window => {
                for tick in previous + 1..=bucket {
                    self.rtt_window[(tick % window) as usize] = 0;
                }
            }
            _ => self.rtt_window.fill(0),
        }
        self.rtt_bucket = Some(bucket);
        let minimum = &mut self.rtt_window[(bucket % window) as usize];
        if rtt > 0 && (*minimum == 0 || rtt < *minimum) {
            *minimum = rtt;
        }
        self.base_rtt = self
            .rtt_window
            .iter()
            .copied()
            .filter(|&value| value > 0)
            .min()
            .unwrap_or(0);
    }

    fn cancel_probe(&mut self, now: u64) {
        if let Some(probe) = self.probe.take() {
            self.change(probe.safe, now);
            self.good = 0;
            self.confirmed_probes = 0;
            self.hold_until = now.saturating_add(15_000);
        }
    }

    fn change(&mut self, next: i32, now: u64) {
        self.current = next;
        self.narrow_loss = 0;
        self.last_change = Some(now);
    }
}

#[cfg(test)]
mod tests {
    use super::{Controller, Sample};

    fn sample(received: i32, lost: i32, rtt_ms: i32, decode_us: i32) -> Sample {
        Sample {
            rtt_ms,
            received_frames: received,
            lost_frames: lost,
            decode_us,
            poor: 0,
        }
    }

    #[test]
    fn preserves_an_explicit_budget_below_the_emergency_floor() {
        let mut policy = Controller::new(750, 60, true);
        for step in 0..26 {
            let (received, lost) = if step < 9 { (14, 46) } else { (60, 0) };
            let sample = Sample {
                rtt_ms: 15,
                received_frames: received,
                lost_frames: lost,
                decode_us: 1000,
                poor: 0,
            };
            assert_eq!(policy.update(sample, step * 1_000, true, 0), 750);
        }
    }

    #[test]
    fn a_conservative_start_can_recover_to_the_separate_ceiling() {
        let mut controller = Controller::with_start(4_000, 30, true, 1_500);
        let healthy = sample(30, 0, 30, 3_000);
        for seconds in 0..8 {
            assert_eq!(controller.update(healthy, seconds * 1_000, true, 0), 1_500);
        }
        for seconds in 8..90 {
            let budget = controller.update(healthy, seconds * 1_000, true, 0);
            assert!((1_500..=4_000).contains(&budget));
        }
        assert_eq!(controller.current, 4_000);
    }

    #[test]
    fn a_confirmed_blackout_cuts_quickly_without_waiting_for_four_seconds() {
        let mut controller = Controller::new(20_000, 60, true);
        assert_eq!(
            controller.update(sample(60, 0, 20, 5_000), 0, true, 0),
            20_000
        );
        assert_eq!(
            controller.update(sample(2, 58, 20, 5_000), 1_000, true, 0),
            10_000
        );
    }

    #[test]
    fn sustained_heavy_loss_cuts_early_and_faster_without_chasing_single_bursts() {
        let mut controller = Controller::new(20_000, 60, true);
        let healthy = sample(60, 0, 20, 5_000);
        let overloaded = sample(42, 18, 20, 5_000);
        assert_eq!(controller.update(healthy, 0, true, 0), 20_000);
        assert_eq!(controller.update(overloaded, 1_000, true, 0), 20_000);
        assert_eq!(controller.update(overloaded, 2_000, true, 0), 14_000);
        assert_eq!(controller.update(overloaded, 3_000, true, 0), 14_000);
        assert_eq!(controller.update(overloaded, 4_000, true, 0), 9_800);
        assert_eq!(controller.update(healthy, 5_000, true, 0), 9_800);

        let mut burst = Controller::new(20_000, 60, true);
        burst.update(healthy, 0, true, 0);
        assert_eq!(burst.update(overloaded, 1_000, true, 0), 20_000);
        assert_eq!(burst.update(healthy, 2_000, true, 0), 20_000);
        assert_eq!(burst.update(overloaded, 3_000, true, 0), 20_000);
    }

    #[test]
    fn blackout_threshold_uses_the_negotiated_frame_rate() {
        let mut controller = Controller::new(8_000, 10, true);
        controller.update(sample(10, 0, 30, 5_000), 0, true, 0);
        assert_eq!(
            controller.update(sample(0, 10, 30, 5_000), 1_000, true, 0),
            4_000
        );
    }

    #[test]
    fn recovery_uses_smaller_initial_probes_on_a_deeply_constrained_link() {
        let mut controller = Controller::new(12_000, 60, true);
        let healthy = sample(60, 0, 1, 1_000);
        let heavy_loss = sample(40, 20, 1, 1_000);
        controller.update(healthy, 0, true, 0);
        assert_eq!(
            controller.update(sample(3, 57, 1, 1_000), 1_000, true, 0),
            6_000
        );
        controller.update(heavy_loss, 2_000, true, 0);
        assert_eq!(controller.update(heavy_loss, 3_000, true, 0), 4_200);
        for seconds in 4..18 {
            assert_eq!(controller.update(healthy, seconds * 1_000, true, 0), 4_200);
        }
        assert_eq!(controller.update(healthy, 18_000, true, 0), 4_700);
        controller.update(healthy, 19_000, true, 0);
        controller.update(healthy, 20_000, true, 0);
        assert_eq!(controller.update(healthy, 21_000, true, 0), 5_200);
    }

    #[test]
    fn one_rtt_spike_or_slow_decode_does_not_reduce_quality() {
        let mut controller = Controller::new(20_000, 60, true);
        controller.update(sample(60, 0, 20, 5_000), 0, true, 0);
        assert_eq!(
            controller.update(sample(60, 0, 500, 5_000), 4_000, true, 0),
            20_000
        );
        assert_eq!(
            controller.update(sample(60, 0, 20, 50_000), 5_000, true, 0),
            20_000
        );
    }

    #[test]
    fn recovery_uses_a_probe_after_sustained_healthy_feedback() {
        let mut controller = Controller::new(20_000, 60, true);
        controller.update(sample(60, 0, 20, 5_000), 0, true, 0);
        assert_eq!(
            controller.update(sample(20, 40, 20, 5_000), 4_000, true, 0),
            14_000
        );
        assert_eq!(
            controller.update(sample(60, 0, 20, 5_000), 19_000, true, 0),
            14_000
        );
        let mut recovered = 14_000;
        for now in [22_000, 25_000, 28_000, 31_000, 34_000, 37_000, 40_000] {
            recovered = controller.update(sample(60, 0, 20, 5_000), now, true, 0);
        }
        assert!(recovered > 14_000);
    }

    fn at_normal_floor() -> Controller {
        let mut controller = Controller::new(12_000, 60, true);
        controller.update(sample(60, 0, 1, 1_000), 0, true, 0);
        for time in [1_000, 2_000, 3_000] {
            controller.update(sample(0, 60, 1, 1_000), time, true, 0);
        }
        assert_eq!(controller.current, 2_000);
        controller
    }

    #[test]
    fn narrow_link_requires_fresh_persistent_frame_loss_at_a_settled_budget() {
        let mut controller = at_normal_floor();
        let loss = sample(8, 4, 1, 1_000);
        for time in [4_000, 5_000] {
            assert_eq!(controller.update(loss, time, false, 15), 2_000);
        }
        assert_eq!(controller.update(loss, 6_000, false, 15), 1_400);
        assert_eq!(controller.update(loss, 8_500, false, 15), 1_400);
        assert_eq!(controller.update(loss, 9_500, false, 15), 1_000);
        assert_eq!(controller.update(loss, 12_500, false, 15), 1_000);
    }

    #[test]
    fn sparse_reports_rtt_and_decoder_pressure_leave_the_normal_floor_alone() {
        let cases = [
            sample(6, 2, 1, 1_000),
            sample(12, 0, 80, 1_000),
            sample(8, 4, 1, 35_000),
        ];
        for report in cases {
            let mut controller = at_normal_floor();
            for seconds in 4..12 {
                assert_eq!(controller.update(report, seconds * 1_000, false, 15), 2_000);
            }
        }
        let mut controller = at_normal_floor();
        let loss = sample(8, 4, 1, 1_000);
        assert_eq!(controller.update(loss, 5_000, false, 15), 2_000);
        // A gap and fresh healthy evidence both discard the first loss sample.
        assert_eq!(controller.update(loss, 12_000, false, 15), 2_000);
        assert_eq!(
            controller.update(sample(12, 0, 1, 1_000), 13_000, false, 15),
            2_000
        );
        assert_eq!(controller.update(loss, 15_000, false, 15), 2_000);
    }

    #[test]
    fn below_the_normal_floor_probes_are_small_and_wait_for_cadence() {
        let mut controller = at_normal_floor();
        for time in [4_000, 5_000, 6_000] {
            assert_eq!(
                controller.update(sample(15, 15, 1, 1_000), time, false, 30),
                2_000
            );
        }
        for time in [7_000, 8_000] {
            controller.update(sample(8, 7, 1, 1_000), time, false, 15);
        }
        assert_eq!(controller.current, 1_400);
        for seconds in 9..17 {
            assert_eq!(
                controller.update(sample(15, 0, 1, 1_000), seconds * 1_000, false, 15),
                1_400
            );
        }
        let clean = sample(60, 0, 1, 1_000);
        assert_eq!(controller.update(clean, 17_000, true, 0), 1_540);
        assert_eq!(
            controller.update(sample(45, 15, 1, 1_000), 18_000, true, 0),
            1_400
        );
        assert_eq!(controller.update(clean, 19_000, true, 0), 1_400);
    }
}
