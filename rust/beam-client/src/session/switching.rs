#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct Screen {
    pub number: u8,
    pub id: i32,
}

#[derive(Clone, Copy)]
struct Flight {
    target: Screen,
    previous_preview: Option<Screen>,
}

#[derive(Default)]
pub(super) struct Switches {
    current: Option<Flight>,
    queued: Option<Screen>,
}

impl Switches {
    pub fn pending(&self) -> bool {
        self.current.is_some()
    }

    pub fn swapping(&self) -> bool {
        self.current
            .is_some_and(|flight| flight.previous_preview.is_some())
    }

    pub fn select(&mut self, target: Screen, send: impl FnOnce(Screen) -> bool) -> bool {
        if self.swapping() {
            return false;
        }
        if self.pending() {
            self.queued = Some(target);
            return true;
        }
        self.submit(
            Flight {
                target,
                previous_preview: None,
            },
            send,
        )
    }

    pub fn swap(
        &mut self,
        target: Screen,
        previous: Screen,
        send: impl FnOnce(Screen) -> bool,
    ) -> bool {
        if self.pending() {
            return false;
        }
        self.submit(
            Flight {
                target,
                previous_preview: Some(previous),
            },
            send,
        )
    }

    fn submit(&mut self, flight: Flight, send: impl FnOnce(Screen) -> bool) -> bool {
        if !send(flight.target) {
            return false;
        }
        self.current = Some(flight);
        true
    }

    pub fn cancel_preview_swap(&mut self) {
        if let Some(flight) = &mut self.current {
            flight.previous_preview = None;
        }
    }

    pub fn finish(&mut self, target: Screen) -> Option<(Option<Screen>, Option<Screen>)> {
        let flight = self.current.filter(|flight| flight.target == target)?;
        self.current = None;
        Some((flight.previous_preview, self.queued.take()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const FIRST: Screen = Screen { number: 1, id: 9 };
    const SECOND: Screen = Screen { number: 2, id: 12 };
    const THIRD: Screen = Screen { number: 3, id: 17 };

    #[test]
    fn rapid_selections_keep_last_intent_without_replacing_live_reply() {
        let mut switches = Switches::default();
        assert!(switches.select(SECOND, |screen| screen == SECOND));
        assert!(switches.select(FIRST, |_| unreachable!()));
        assert!(switches.select(THIRD, |_| unreachable!()));
        assert!(!switches.swap(FIRST, SECOND, |_| unreachable!()));
        assert_eq!(switches.finish(FIRST), None);
        assert_eq!(switches.finish(SECOND), Some((None, Some(THIRD))));
        assert!(switches.select(THIRD, |screen| screen == THIRD));
        assert_eq!(switches.finish(THIRD), Some((None, None)));
    }

    #[test]
    fn closing_preview_during_exchange_cancels_only_reopening() {
        let mut switches = Switches::default();
        assert!(!switches.swap(SECOND, FIRST, |_| false));
        assert!(switches.swap(SECOND, FIRST, |_| true));
        assert!(!switches.select(THIRD, |_| unreachable!()));
        switches.cancel_preview_swap();
        assert!(switches.select(THIRD, |_| unreachable!()));
        assert_eq!(switches.finish(SECOND), Some((None, Some(THIRD))));
        assert!(switches.swap(FIRST, SECOND, |_| true));
        assert_eq!(switches.finish(FIRST), Some((Some(SECOND), None)));
    }
}
