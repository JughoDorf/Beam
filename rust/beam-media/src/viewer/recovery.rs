use std::time::{Duration, Instant};

const STALL: Duration = Duration::from_millis(1500);
const REQUEST_GAP: Duration = Duration::from_millis(900);
const RECOVERY_TIMEOUT: Duration = Duration::from_secs(8);

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Cause {
    Link,
    Graphics,
}

impl Cause {
    pub(super) fn notice(self) -> &'static str {
        match self {
            Self::Link => "Восстановление соединения…",
            Self::Graphics => "Восстанавливаем изображение…",
        }
    }
}

#[derive(Clone, Copy, Default)]
pub struct RecoveryStats {
    pub link_interruptions: u32,
    pub graphics_interruptions: u32,
    pub recovered_in_place: u32,
    pub longest_recovery_ms: u64,
    pub viewer_idr_requests: u32,
    pub expired: bool,
}

#[derive(Default)]
pub(super) struct Recovery {
    last_frame: Option<Instant>,
    first_media: Option<Instant>,
    last_request: Option<Instant>,
    incident: Option<(Cause, Instant)>,
    pub(super) stats: RecoveryStats,
}

impl Recovery {
    pub(super) fn cause(&self) -> Option<Cause> {
        self.incident.map(|(cause, _)| cause)
    }

    pub(super) fn frame_presented(&mut self, now: Instant) -> bool {
        self.last_frame = Some(now);
        self.last_request = None;
        if let Some((_, since)) = self.incident.take() {
            self.measure(now, since);
            self.stats.recovered_in_place += 1;
            return true;
        }
        false
    }

    pub(super) fn media_received(&mut self, now: Instant) {
        self.first_media.get_or_insert(now);
    }

    pub(super) fn stalled(&self, now: Instant) -> bool {
        self.last_frame
            .or(self.first_media)
            .is_some_and(|last| now.saturating_duration_since(last) >= STALL)
    }

    pub(super) fn request(&mut self, now: Instant, cause: Cause) -> (bool, bool) {
        let changed = self.incident.is_none();
        if changed {
            self.incident = Some((cause, now));
            match cause {
                Cause::Link => self.stats.link_interruptions += 1,
                Cause::Graphics => self.stats.graphics_interruptions += 1,
            }
        }
        let send = self
            .last_request
            .is_none_or(|last| now.saturating_duration_since(last) >= REQUEST_GAP);
        if send {
            self.last_request = Some(now);
            self.stats.viewer_idr_requests += 1;
        }
        (changed, send)
    }

    pub(super) fn check_deadline(&mut self, now: Instant) -> Option<Cause> {
        let (cause, since) = self.incident?;
        if now.saturating_duration_since(since) < RECOVERY_TIMEOUT {
            return None;
        }
        self.measure(now, since);
        self.stats.expired = true;
        Some(cause)
    }

    fn measure(&mut self, now: Instant, since: Instant) {
        self.stats.longest_recovery_ms = self
            .stats
            .longest_recovery_ms
            .max(now.saturating_duration_since(since).as_millis() as u64);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_blackout_requests_keyframes_and_clears_after_recovery() {
        let now = Instant::now();
        let mut recovery = Recovery::default();
        assert!(!recovery.stalled(now + STALL));
        recovery.frame_presented(now);
        let loss = now + STALL;
        assert!(recovery.stalled(loss));
        assert_eq!(recovery.request(loss, Cause::Link), (true, true));
        assert_eq!(
            recovery.request(loss + Duration::from_millis(100), Cause::Link),
            (false, false)
        );
        assert_eq!(
            recovery.request(loss + REQUEST_GAP, Cause::Link),
            (false, true)
        );
        assert!(recovery.frame_presented(loss + REQUEST_GAP));
        assert!(recovery.cause().is_none());
        assert_eq!(recovery.stats.recovered_in_place, 1);
        assert_eq!(recovery.stats.longest_recovery_ms, 900);
        assert_eq!(recovery.stats.viewer_idr_requests, 2);
    }

    #[test]
    fn traffic_without_a_decodable_picture_starts_recovery() {
        let now = Instant::now();
        let mut recovery = Recovery::default();
        recovery.media_received(now);
        recovery.media_received(now + STALL / 2);
        assert!(recovery.stalled(now + STALL));
    }

    #[test]
    fn repeated_reset_cannot_extend_the_recovery_window() {
        let now = Instant::now();
        let mut recovery = Recovery::default();
        recovery.request(now, Cause::Graphics);
        recovery.request(now + RECOVERY_TIMEOUT - REQUEST_GAP, Cause::Graphics);
        assert_eq!(
            recovery
                .check_deadline(now + RECOVERY_TIMEOUT)
                .map(Cause::notice),
            Some("Восстанавливаем изображение…")
        );
        assert!(recovery.stats.expired);
        assert_eq!(recovery.stats.graphics_interruptions, 1);
    }
}
