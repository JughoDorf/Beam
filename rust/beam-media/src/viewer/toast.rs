use std::time::{Duration, Instant};

const LIFETIME: Duration = Duration::from_secs(2);
const FADE: Duration = Duration::from_millis(180);
const NETWORK_COOLDOWN: Duration = Duration::from_secs(30);

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Tone {
    Blue,
    Green,
    Amber,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Motion {
    pub opacity: u8,
    pub up: u8,
}

struct Toast {
    text: String,
    tone: Tone,
    entered: Instant,
    expires: Option<Instant>,
}

#[derive(Default)]
pub(super) struct Toasts {
    current: Option<Toast>,
    last_paint: Option<Motion>,
    dirty: bool,
    recovering: bool,
    poor: bool,
    last_warning: Option<Instant>,
}

impl Toasts {
    pub fn show(&mut self, now: Instant, text: impl Into<String>, tone: Tone) {
        if self.recovering {
            return;
        }
        let entered = if self.current.is_some() {
            now.checked_sub(FADE).unwrap_or(now)
        } else {
            now
        };
        self.current = Some(Toast {
            text: text.into(),
            tone,
            entered,
            expires: Some(now + LIFETIME),
        });
        self.dirty = true;
    }

    pub fn mode(&mut self, now: Instant, enabled: bool, text: impl Into<String>, tone: Tone) {
        if enabled {
            self.show(now, text, tone);
        }
    }

    pub fn connection(&mut self, now: Instant, recovering: bool) {
        if recovering == self.recovering {
            return;
        }
        self.recovering = recovering;
        if recovering {
            self.current = Some(Toast {
                text: "Восстановление соединения…".into(),
                tone: Tone::Amber,
                entered: now,
                expires: None,
            });
            self.dirty = true;
        } else {
            self.show(now, "Соединение восстановлено", Tone::Green);
        }
    }

    pub fn network(&mut self, now: Instant, poor: bool, enabled: bool) {
        let began = poor && !self.poor;
        self.poor = poor;
        if enabled
            && began
            && !self.recovering
            && self
                .last_warning
                .is_none_or(|last| now.saturating_duration_since(last) >= NETWORK_COOLDOWN)
        {
            self.last_warning = Some(now);
            self.show(now, "Нестабильное соединение", Tone::Amber);
        }
    }

    fn motion(toast: &Toast, now: Instant) -> Motion {
        let unit = |time: Duration| (time.as_secs_f32() / FADE.as_secs_f32()).min(1.0);
        let fade_in = unit(now.saturating_duration_since(toast.entered));
        let fade_out = toast
            .expires
            .map_or(1.0, |end| unit(end.saturating_duration_since(now)));
        let ease = |part: f32| 1.0 - (1.0 - part).powi(3);
        Motion {
            opacity: (ease(fade_in).min(ease(fade_out)) * 100.0).round() as u8,
            up: ((1.0 - ease(fade_in).min(ease(fade_out))) * 7.0).round() as u8,
        }
    }

    pub fn tick(&mut self, now: Instant) -> bool {
        if self
            .current
            .as_ref()
            .and_then(|toast| toast.expires)
            .is_some_and(|end| now >= end)
        {
            self.current = None;
        }
        let next = self.current.as_ref().map(|toast| Self::motion(toast, now));
        let changed = self.last_paint != next;
        self.last_paint = next;
        changed | std::mem::take(&mut self.dirty)
    }

    pub fn view(&self) -> Option<(&str, Tone, Motion)> {
        let current = self.current.as_ref()?;
        Some((&current.text, current.tone, self.last_paint?))
    }

    pub fn wait(&self, now: Instant) -> Option<Duration> {
        let toast = self.current.as_ref()?;
        if now.saturating_duration_since(toast.entered) < FADE {
            return Some(Duration::from_millis(16));
        }
        let end = toast.expires?;
        let left = end.saturating_duration_since(now);
        Some(if left <= FADE {
            left.min(Duration::from_millis(16))
        } else {
            left - FADE
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_network_incident_can_notify_again_after_thirty_seconds() {
        let now = Instant::now();
        let mut toasts = Toasts::default();
        toasts.network(now, true, true);
        toasts.tick(now + LIFETIME);
        // A persistent condition is not a new incident.
        toasts.network(now + NETWORK_COOLDOWN, true, true);
        toasts.tick(now + NETWORK_COOLDOWN);
        assert!(toasts.view().is_none());
        toasts.network(now + NETWORK_COOLDOWN, false, true);
        toasts.network(now + NETWORK_COOLDOWN, true, true);
        toasts.tick(now + NETWORK_COOLDOWN);
        assert_eq!(toasts.view().unwrap().0, "Нестабильное соединение");
    }

    #[test]
    fn reuses_the_same_place_and_expires_two_seconds_from_last_change() {
        let now = Instant::now();
        let mut toasts = Toasts::default();
        toasts.show(now, "Первое", Tone::Blue);
        assert!(toasts.tick(now));
        let edit = now + Duration::from_millis(150);
        toasts.show(edit, "Второе", Tone::Green);
        assert!(toasts.tick(edit));
        let view = toasts.view().unwrap();
        assert_eq!(view.0, "Второе");
        assert_eq!(view.2.up, 0);
        assert!(!toasts.tick(edit + Duration::from_secs(1)));
        assert!(toasts.tick(edit + LIFETIME));
        assert!(toasts.view().is_none());
    }

    #[test]
    fn pins_connection_status_and_keeps_network_warnings_below_the_limit() {
        let now = Instant::now();
        let mut toasts = Toasts::default();
        toasts.network(now, true, true);
        toasts.tick(now + LIFETIME);
        toasts.network(now + LIFETIME, false, true);
        toasts.network(now + LIFETIME * 2, true, true);
        toasts.tick(now + LIFETIME * 2);
        assert!(toasts.view().is_none());
        let next = now + NETWORK_COOLDOWN;
        toasts.connection(next, true);
        toasts.show(next, "Звук выключен", Tone::Blue);
        toasts.tick(next + LIFETIME * 3);
        assert_eq!(toasts.view().unwrap().0, "Восстановление соединения…");
        toasts.connection(next + LIFETIME * 3, false);
        toasts.tick(next + LIFETIME * 3);
        assert_eq!(toasts.view().unwrap().0, "Соединение восстановлено");
    }
}
