const CAP_MS: usize = 512;
const OVERFLOW: usize = CAP_MS + 1;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Percentile {
    pub ms: u16,
    pub samples: u64,
    pub capped: bool,
}

impl std::fmt::Display for Percentile {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        if self.capped {
            write!(out, "≥{}", self.ms)
        } else {
            write!(out, "{}", self.ms)
        }
    }
}

pub struct Histogram {
    bins: [u64; OVERFLOW + 1],
    samples: u64,
}

impl Default for Histogram {
    fn default() -> Self {
        Self {
            bins: [0; OVERFLOW + 1],
            samples: 0,
        }
    }
}

impl Histogram {
    pub fn record(&mut self, us: u64) {
        let ms = us.div_ceil(1000).min(OVERFLOW as u64) as usize;
        self.bins[ms] += 1;
        self.samples += 1;
    }

    pub fn p95(&self) -> Option<Percentile> {
        if self.samples == 0 {
            return None;
        }
        let rank = self.samples - self.samples / 20;
        let mut total = 0;
        let ms = self.bins.iter().position(|count| {
            total += count;
            total >= rank
        })?;
        Some(Percentile {
            ms: ms.min(CAP_MS) as u16,
            samples: self.samples,
            capped: ms == OVERFLOW,
        })
    }
}
