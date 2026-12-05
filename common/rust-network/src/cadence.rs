//! A stream's emergency frame-rate limit and encoder admission deadlines.

pub(crate) struct Cadence {
    ceiling: i32,
    floor: i32,
    limit: i32,
    safe: i32,
    pending_received: i32,
    pending_lost: i32,
    heavy: u32,
    failures: u32,
    confirmed_probes: u32,
    last: Option<u64>,
    changed: u64,
    healthy: u64,
    hold_until: u64,
    probe_good: Option<u64>,
    encoder_backoff: bool,
    minimum_budget_step: bool,
}

impl Cadence {
    pub(crate) fn new(fps: i32) -> Self {
        let ceiling = fps.clamp(1, 1_000);
        Self {
            ceiling,
            floor: ceiling.min(15),
            limit: 0,
            safe: 0,
            pending_received: 0,
            pending_lost: 0,
            heavy: 0,
            failures: 0,
            confirmed_probes: 0,
            last: None,
            changed: 0,
            healthy: 0,
            hold_until: 0,
            probe_good: None,
            encoder_backoff: false,
            minimum_budget_step: false,
        }
    }

    pub(crate) fn limit(&self) -> i32 {
        self.limit
    }

    pub(crate) fn can_probe_bitrate(&self, now: u64) -> bool {
        self.probe_good.is_none()
            && (self.limit == 0 || self.limit >= 30 || (self.failures > 0 && now < self.hold_until))
    }

    pub(crate) fn update(
        &mut self,
        received: i32,
        lost: i32,
        at_floor: bool,
        now: u64,
        rate_unresponsive: bool,
        at_minimum_budget: bool,
        allow_probe: bool,
    ) {
        let mut received = received.clamp(0, 100_000);
        let mut lost = lost.clamp(0, 100_000);
        let elapsed = if let Some(last) = self.last {
            if now <= last {
                return;
            }
            let elapsed = now - last;
            if elapsed < 750 {
                self.pending_received = (self.pending_received + received).min(1_000_000);
                self.pending_lost = (self.pending_lost + lost).min(1_000_000);
                return;
            }
            elapsed
        } else {
            0
        };
        if elapsed <= 6_000 {
            received += self.pending_received;
            lost += self.pending_lost;
        }
        self.pending_received = 0;
        self.pending_lost = 0;
        self.last = Some(now);
        if rate_unresponsive || elapsed > 6_000 {
            self.confirmed_probes = 0;
        }
        if elapsed > 6_000 {
            // A report gap cannot certify an upward probe.
            self.cancel_probe(now);
            self.heavy = 0;
            self.healthy = 0;
            self.hold_until = now.saturating_add(15_000);
        }

        let total = received + lost;
        // A 750 ms sample at 10 FPS can contain only seven frames.
        let evidence = if self.limit == 10 { 7 } else { 8 };
        let enough_frames = total >= if self.limit > 0 { evidence } else { 20 };
        let loss_100 = i64::from(lost) * 100;
        let emergency_step = at_minimum_budget && self.limit == 15;
        if emergency_step != self.minimum_budget_step {
            self.minimum_budget_step = emergency_step;
            self.heavy = 0;
        }
        let heavy_threshold = if rate_unresponsive && !emergency_step {
            8
        } else if at_floor && self.limit > 0 {
            30
        } else {
            50
        };
        let heavy = enough_frames && loss_100 >= i64::from(total) * heavy_threshold;
        if self.probe_good.is_some() && enough_frames && loss_100 >= i64::from(total) * 8 {
            self.limit = self.safe;
            self.probe_good = None;
            self.healthy = 0;
            self.heavy = 0;
            self.encoder_backoff = false;
            self.failures = (self.failures + 1).min(3);
            self.confirmed_probes = 0;
            let retry = if at_floor && self.safe <= 25 && self.failures == 1 {
                8_000
            } else {
                (15_000 << self.failures.min(2)).min(60_000)
            };
            self.hold_until = now.saturating_add(retry);
            self.changed = now;
            return;
        }
        if (at_floor || rate_unresponsive) && heavy {
            self.healthy = 0;
            self.heavy = self.heavy.saturating_add(1);
            if self.heavy >= 2 && (self.limit == 0 || now - self.changed >= 1_000) {
                let current = if self.limit > 0 {
                    self.limit
                } else {
                    self.ceiling
                };
                // After the initial emergency cut, retain more motion when a
                // capped stream can shed load in a smaller step.
                let next = if emergency_step {
                    10
                } else {
                    self.floor
                        .max(if at_floor && self.limit > 0 && current <= 30 {
                            current * 2 / 3
                        } else {
                            current / 2
                        })
                };
                if next < current {
                    self.limit = next;
                    self.safe = next;
                    self.changed = now;
                    self.confirmed_probes = 0;
                    self.encoder_backoff = !at_floor && self.failures == 0;
                    self.hold_until =
                        now.saturating_add(if self.encoder_backoff { 8_000 } else { 15_000 });
                    self.probe_good = None;
                }
                self.heavy = 0;
            }
            return;
        }
        self.heavy = 0;
        if total < evidence || elapsed > 6_000 {
            self.cancel_probe(now);
            self.healthy = 0;
            return;
        }

        let credited = elapsed.min(2_500);
        if lost > 0 {
            // A single lost frame costs one interval of credit. Sustained
            // losses invalidate the healthy window.
            self.healthy = if loss_100 >= i64::from(total) * 8 {
                0
            } else {
                self.healthy.saturating_sub(credited)
            };
            if let Some(good) = &mut self.probe_good {
                *good = 0;
                if now - self.changed >= 10_000 {
                    self.cancel_probe(now);
                }
            }
            return;
        }
        self.healthy = (self.healthy + credited).min(60_000);
        if self.limit == 0 {
            return;
        }
        if let Some(good) = &mut self.probe_good {
            *good += credited;
            if *good < 5_000 {
                if now - self.changed >= 10_000 {
                    self.cancel_probe(now);
                }
                return;
            }
            self.probe_good = None;
            self.safe = self.limit;
            if self.failures > 0 && !rate_unresponsive {
                self.confirmed_probes = (self.confirmed_probes + 1).min(2);
            }
            if self.limit >= self.ceiling {
                self.limit = 0;
                self.safe = 0;
                self.failures = 0;
                self.confirmed_probes = 0;
                return;
            }
            // Give bitrate the next observation after confirming a usable
            // interactive rate. Keep recovering motion if bitrate has no probe.
            if self.limit >= 30 {
                return;
            }
        }
        // An above-floor overshoot can clear once an encoder reset settles.
        let short_retry = at_floor && self.limit <= 25 && self.failures == 1;
        let recovery_ms = if short_retry || (self.encoder_backoff && !rate_unresponsive) {
            8_000
        } else {
            15_000
        };
        if allow_probe
            && self.healthy >= recovery_ms
            && now >= self.hold_until
            && now - self.changed >= 5_000
        {
            self.safe = self.limit;
            // After a failed probe, require two smaller steps to hold without
            // loss before resuming the normal ramp. Keep the failure count so
            // repeated rollbacks on a persistently narrow link still back off.
            let cautious =
                at_floor && self.limit < 30 && self.failures > 0 && self.confirmed_probes < 2;
            let step = if cautious {
                (self.limit / 10).max(2)
            } else {
                (self.limit / 5).max(5)
            };
            self.limit = self.ceiling.min(self.limit + step);
            self.probe_good = Some(0);
            self.changed = now;
        }
    }

    fn cancel_probe(&mut self, now: u64) {
        if self.probe_good.take().is_some() {
            self.limit = self.safe;
            self.healthy = 0;
            self.encoder_backoff = false;
            self.confirmed_probes = 0;
            self.changed = now;
            self.hold_until = now.saturating_add(15_000);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::Cadence;

    #[test]
    fn narrow_link_uses_an_intermediate_limit_and_retries_a_failed_probe_in_smaller_steps() {
        let mut cadence = Cadence::new(60);
        for time in [0, 1_000] {
            cadence.update(18, 42, true, time, false, false, true);
        }
        assert_eq!(cadence.limit(), 30);
        for time in [2_000, 3_000] {
            cadence.update(18, 12, true, time, false, false, true);
        }
        assert_eq!(cadence.limit(), 20);
        for seconds in 4..=18 {
            cadence.update(20, 0, true, seconds * 1_000, false, false, true);
        }
        assert_eq!(cadence.limit(), 25);
        cadence.update(15, 10, true, 19_000, false, false, true);
        assert_eq!(cadence.limit(), 20);
        for seconds in 20..27 {
            cadence.update(20, 0, true, seconds * 1_000, false, false, true);
            assert_eq!(cadence.limit(), 20);
        }
        cadence.update(20, 0, true, 27_000, false, false, true);
        assert_eq!(cadence.limit(), 22);
        for seconds in 28..=32 {
            cadence.update(22, 0, true, seconds * 1_000, false, false, true);
        }
        assert_eq!(cadence.limit(), 24);
        cadence.update(15, 9, true, 33_000, false, false, true);
        for seconds in 34..93 {
            cadence.update(22, 0, true, seconds * 1_000, false, false, true);
            assert_eq!(cadence.limit(), 22);
        }
        cadence.update(22, 0, true, 93_000, false, false, true);
        assert_eq!(cadence.limit(), 24);
    }

    #[test]
    fn two_clean_smaller_probes_restore_normal_steps_after_a_rollback() {
        let mut cadence = Cadence::new(30);
        cadence.update(0, 30, true, 0, false, false, true);
        cadence.update(0, 30, true, 1_000, false, false, true);
        for seconds in 2..=16 {
            cadence.update(15, 0, true, seconds * 1_000, false, false, true);
        }
        assert_eq!(cadence.limit(), 20);
        cadence.update(16, 4, true, 17_000, false, false, true);
        assert_eq!(cadence.limit(), 15);

        for (start, end, received, expected) in [
            (18, 25, 15, 17),
            (26, 30, 17, 19),
            (31, 35, 19, 24),
            (36, 40, 24, 29),
            (41, 45, 29, 30),
            (46, 50, 30, 0),
        ] {
            for seconds in start..=end {
                cadence.update(received, 0, true, seconds * 1_000, false, false, true);
            }
            assert_eq!(cadence.limit(), expected, "at {end}s");
        }
    }

    #[test]
    fn persistent_loss_at_the_minimum_budget_can_use_ten_fps_and_recover() {
        let mut cadence = Cadence::new(30);
        for time in [0, 1_000] {
            cadence.update(0, 30, true, time, false, false, true);
        }
        for time in [2_000, 3_000, 4_000] {
            cadence.update(10, 5, true, time, false, false, true);
        }
        assert_eq!(cadence.limit(), 15);
        cadence.update(10, 5, true, 5_000, false, true, true);
        assert_eq!(cadence.limit(), 15);
        cadence.update(13, 2, true, 6_000, true, true, true);
        cadence.update(10, 5, true, 7_000, false, true, true);
        assert_eq!(cadence.limit(), 15);
        cadence.update(10, 5, true, 8_000, false, true, true);
        assert_eq!(cadence.limit(), 10);
        for time in (8_750..23_000).step_by(750) {
            cadence.update(7, 0, true, time, false, true, true);
        }
        assert_eq!(cadence.limit(), 10);
        cadence.update(7, 0, true, 23_000, false, true, true);
        assert_eq!(cadence.limit(), 15);
        cadence.update(8, 7, true, 24_000, false, true, true);
        assert_eq!(cadence.limit(), 10);
        for seconds in 25..=65 {
            let fps = cadence.limit().max(10);
            cadence.update(fps, 0, true, seconds * 1_000, false, true, true);
        }
        assert_eq!(cadence.limit(), 0);
    }
}

/// Zero-initialized, owned by the encoder thread. Probing readiness never consumes a slot.
#[repr(C)]
#[derive(Default)]
pub struct FrameAdmission {
    next_ns: u64,
    period_ns: u64,
    fps: i32,
    armed: u32,
}

impl FrameAdmission {
    pub fn wait_ns(&mut self, now: u64, fps: i32) -> u64 {
        if fps != self.fps || fps <= 0 {
            self.fps = fps;
            self.armed = 0;
            if fps <= 0 {
                return 0;
            }
            self.period_ns = 1_000_000_000 / fps.clamp(1, 1_000) as u64;
        }
        if self.armed == 0 {
            return 0;
        }
        self.next_ns
            .saturating_sub(now)
            .saturating_sub(self.period_ns / 4)
    }

    pub fn sent(&mut self, now: u64) {
        if self.fps <= 0 {
            return;
        }
        // A long stall starts from the newest frame, without a catch-up burst.
        let start = if self.armed == 0 || now.saturating_sub(self.next_ns) >= self.period_ns {
            now
        } else {
            self.next_ns
        };
        self.next_ns = start.saturating_add(self.period_ns);
        self.armed = 1;
    }
}

/// One pending explicit recovery request per encoder, including after capture filtering.
#[repr(C)]
pub(crate) struct KeyframeRecovery {
    next_ns: i64,
    pending: u32,
    reserved: u32,
}

const _: () = {
    assert!(std::mem::size_of::<FrameAdmission>() == 24);
    assert!(std::mem::size_of::<KeyframeRecovery>() == 16);
};

#[unsafe(no_mangle)]
extern "C" fn beam_net_frame_admission_wait_ns(
    gate: &mut FrameAdmission,
    now_ns: u64,
    fps: i32,
) -> u64 {
    gate.wait_ns(now_ns, fps)
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_frame_admission_sent(gate: &mut FrameAdmission, now_ns: u64) {
    gate.sent(now_ns);
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_keyframe_ready(gate: &KeyframeRecovery, now_ns: i64) -> u32 {
    u32::from(gate.pending != 0 && now_ns >= gate.next_ns)
}

#[unsafe(no_mangle)]
extern "C" fn beam_net_keyframe_submitted(gate: &mut KeyframeRecovery, now_ns: i64) {
    gate.pending = 0;
    gate.next_ns = now_ns.saturating_add(150_000_000);
}
