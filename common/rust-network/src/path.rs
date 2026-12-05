#[derive(Clone, Copy, Default)]
pub(crate) struct Signal {
    pub spread_ms: i32,
    pub missing_permille: Option<i32>,
}

#[derive(Default)]
pub(crate) struct Protection {
    current: Option<i32>,
    last: Option<u64>,
    clean: u8,
}

impl Protection {
    pub fn update(&mut self, signal: Signal, ceiling: i32, now: u64) -> i32 {
        let ceiling = ceiling.clamp(0, 80);
        let current = self.current.unwrap_or(ceiling).min(ceiling);
        let Some(missing) = signal.missing_permille else {
            return current;
        };
        if self.last.is_some_and(|last| now.saturating_sub(last) < 500) {
            return current;
        }
        self.last = Some(now);
        // The FEC wire percentage counts parity per data shard. Budget a
        // safety margin above observed loss, while keeping the configured cap.
        let desired = if missing <= 2 {
            if signal.spread_ms <= 4 { 4 } else { 8 }
        } else {
            (missing * 3 / 10 + 5).max(8)
        }
        .min(ceiling);
        let next = if desired > current {
            self.clean = 0;
            desired
        } else if desired < current {
            self.clean = self.clean.saturating_add(1);
            if self.clean >= 4 {
                (current - 2).max(desired)
            } else {
                current
            }
        } else {
            self.clean = 0;
            current
        };
        self.current = Some(next);
        next
    }
}
