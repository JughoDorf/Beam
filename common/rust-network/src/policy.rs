//! The Beam 2.4.0 (R13) bitrate controller. Time is provided by the stream owner.

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Sample {
    rtt_ms: i32,
    received_frames: i32,
    lost_frames: i32,
    decode_us: i32,
    poor: u32,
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
    good: u64,
    probe: Option<Probe>,
    failures: u32,
    confirmed_probes: u32,
    hold_until: u64,
}

struct Probe {
    safe: i32,
    good: u64,
}

impl Controller {
    pub(crate) fn new(ceiling_kbps: i32, fps: i32, quality_guard: bool) -> Self {
        let ceiling = ceiling_kbps.clamp(1_000, 1_000_000);
        Self {
            ceiling,
            floor: ceiling.min(2_000),
            current: ceiling,
            fps: fps.max(1),
            quality_guard,
            ..Self::default()
        }
    }

    pub(crate) fn update(&mut self, mut sample: Sample, now: u64, allow_recovery: bool) -> i32 {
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
            if elapsed < 750 {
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
            self.good = 0;
            self.warm_until = now.saturating_add(3_000);
        }

        self.observe_rtt(sample.rtt_ms, now, elapsed > 6_000);
        let total = sample.received_frames + sample.lost_frames;
        let evidence = self.fps.min(20);
        if total < evidence.min(8) {
            self.cancel_probe(now);
            self.bad = 0;
            self.severe = 0;
            self.good = 0;
            return self.current;
        }
        let loss = total >= evidence && sample.lost_frames * 100 >= total * 2;
        let severe_loss = total >= evidence && sample.lost_frames * 100 >= total * 8;
        let blackout = total >= 20 && sample.lost_frames * 100 >= total * 90;
        if !blackout && (now - start < 4_000 || now < self.warm_until) {
            return self.current;
        }
        let inflated =
            self.base_rtt > 0 && sample.rtt_ms > self.base_rtt + (self.base_rtt / 2).max(15);
        let slow_decode = sample.decode_us > 1_000_000 / self.fps + 2_000;
        let warned_loss =
            !self.quality_guard && sample.poor != 0 && sample.lost_frames > 0 && !slow_decode;
        self.severe = if severe_loss {
            (self.severe + 1).min(2)
        } else {
            0
        };

        if loss || warned_loss || inflated {
            self.good = 0;
            if let Some(probe) = &mut self.probe {
                probe.good = 0;
            }
            self.bad += 1;
            let failed_probe = self.probe.is_some() && (severe_loss || self.bad >= 2);
            let cut_interval = if blackout { 1_000 } else { 4_000 };
            let can_cut = self
                .last_change
                .is_none_or(|last| now - last >= cut_interval);
            if (severe_loss || self.bad >= 2) && (failed_probe || can_cut) {
                let deep_backoff = (loss || warned_loss)
                    && (!self.quality_guard || inflated || self.severe >= 2 || blackout);
                let minimum = if deep_backoff {
                    self.floor
                } else {
                    self.floor.max(self.ceiling * 65 / 100)
                };
                let factor = if blackout {
                    50
                } else if severe_loss {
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
        }
        if allow_recovery
            && self.good >= 15_000
            && now >= self.hold_until
            && self.last_change.is_none_or(|last| now - last >= 3_000)
            && self.current < self.ceiling
        {
            let divisor = if self.failures > 0 { 10 } else { 5 };
            let step = (self.ceiling / 10)
                .max(500)
                .min((self.current / divisor).max(500));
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
        self.last_change = Some(now);
    }
}
