use std::{
    collections::{BTreeMap, VecDeque},
    sync::Mutex,
    time::{Duration, Instant},
};

const WINDOW: Duration = Duration::from_secs(5 * 60);
const MAX_KEYS: usize = 4096;

type History = BTreeMap<String, VecDeque<Instant>>;

static ATTEMPTS: Mutex<Attempts> = Mutex::new(Attempts {
    names: BTreeMap::new(),
    addresses: BTreeMap::new(),
    last_sweep: None,
});

struct Attempts {
    names: History,
    addresses: History,
    last_sweep: Option<Instant>,
}

impl Attempts {
    fn start(&mut self, name: String, address: String, now: Instant) -> bool {
        if name.is_empty() || name.len() > 64 || address.is_empty() || address.len() > 128 {
            return false;
        }
        let full = self.names.len() >= MAX_KEYS || self.addresses.len() >= MAX_KEYS;
        let interval = Duration::from_secs(if full { 1 } else { 30 });
        if self
            .last_sweep
            .is_none_or(|last| now.duration_since(last) >= interval)
        {
            for table in [&mut self.names, &mut self.addresses] {
                table.retain(|_, entries| {
                    prune(entries, now);
                    !entries.is_empty()
                });
            }
            self.last_sweep = Some(now);
        }
        if !allowed(&mut self.names, &name, 5, now)
            || !allowed(&mut self.addresses, &address, 10, now)
        {
            return false;
        }
        self.names.entry(name).or_default().push_back(now);
        self.addresses.entry(address).or_default().push_back(now);
        true
    }
}

fn prune(entries: &mut VecDeque<Instant>, now: Instant) {
    while entries
        .front()
        .is_some_and(|first| now.duration_since(*first) > WINDOW)
    {
        entries.pop_front();
    }
}

fn allowed(table: &mut History, key: &str, limit: usize, now: Instant) -> bool {
    match table.get_mut(key) {
        Some(entries) => {
            prune(entries, now);
            entries.len() < limit
        }
        None => table.len() < MAX_KEYS,
    }
}

pub fn start(name: String, address: String) -> bool {
    let mut state = ATTEMPTS.lock().expect("Beam login history");
    state.start(name, address, Instant::now())
}

pub fn succeeded(name: &str, address: &str) {
    let mut state = ATTEMPTS.lock().expect("Beam login history");
    state.names.remove(name);
    state.addresses.remove(address);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn applies_both_existing_limits_until_the_window_expires() {
        let mut state = Attempts {
            names: BTreeMap::new(),
            addresses: BTreeMap::new(),
            last_sweep: None,
        };
        let now = Instant::now();
        for _ in 0..5 {
            assert!(state.start("one".into(), "address".into(), now));
        }
        assert!(!state.start("one".into(), "other".into(), now));
        for _ in 0..5 {
            assert!(state.start("two".into(), "address".into(), now));
        }
        assert!(!state.start("three".into(), "address".into(), now));
        assert!(!state.start("one".into(), "address".into(), now + WINDOW));
        assert!(state.start(
            "one".into(),
            "address".into(),
            now + WINDOW + Duration::from_secs(1)
        ));
    }
}
