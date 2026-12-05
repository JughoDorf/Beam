use std::{
    collections::HashMap,
    ffi::c_void,
    ptr::{self, NonNull},
    slice,
    time::{Duration, Instant},
};

use crate::server_info::Text;

const PER_KIND: usize = 16;
const LIFETIME: Duration = Duration::from_secs(300);
type Release = unsafe extern "C" fn(NonNull<c_void>);

struct Owner {
    value: Option<NonNull<c_void>>,
    release: Release,
}

impl Owner {
    fn into_raw(mut self) -> *mut c_void {
        self.value.take().expect("pending pairing owner").as_ptr()
    }
}

impl Drop for Owner {
    fn drop(&mut self) {
        if let Some(value) = self.value {
            unsafe { (self.release)(value) };
        }
    }
}

struct Pending {
    owner: Owner,
    moonlight: bool,
    expires: Instant,
}

#[derive(Default)]
struct Registry {
    pending: HashMap<Vec<u8>, Pending>,
}

impl Registry {
    fn can_add(&self, id: &[u8], moonlight: bool) -> bool {
        if !(1..=128).contains(&id.len()) {
            return false;
        }
        self.pending
            .get(id)
            .is_some_and(|entry| entry.moonlight == moonlight)
            || self
                .pending
                .values()
                .filter(|entry| entry.moonlight == moonlight)
                .count()
                < PER_KIND
    }

    fn add(
        &mut self,
        id: &[u8],
        moonlight: bool,
        owner: Owner,
        now: Instant,
    ) -> Result<Option<Pending>, ()> {
        if !self.can_add(id, moonlight) {
            return Err(());
        }
        Ok(self.pending.insert(
            id.to_vec(),
            Pending {
                owner,
                moonlight,
                expires: now + LIFETIME,
            },
        ))
    }

    fn take_if(&mut self, matches: impl Fn(&Pending) -> bool) -> Option<Pending> {
        self.pending
            .extract_if(|_, entry| matches(entry))
            .next()
            .map(|(_, entry)| entry)
    }
}

#[repr(C)]
struct View {
    value: *mut c_void,
    seconds_left: u32,
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_pairings_new() -> *mut Registry {
    Box::into_raw(Box::new(Registry::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_free(registry: *mut Registry) {
    if !registry.is_null() {
        drop(unsafe { Box::from_raw(registry) });
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_pairings_lifetime_seconds() -> u32 {
    LIFETIME.as_secs() as u32
}

// The pairing mutex serializes all access. The caller retains returned borrowed
// pointers only while holding that mutex and while the entry is still present.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_can_add(
    registry: &Registry,
    id: Text,
    moonlight: bool,
) -> bool {
    !id.is_missing() && registry.can_add(unsafe { id.bytes() }, moonlight)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_add(
    registry: &mut Registry,
    id: Text,
    moonlight: bool,
    value: NonNull<c_void>,
    release: Release,
    replaced: &mut *mut c_void,
) -> bool {
    let owner = Owner {
        value: Some(value),
        release,
    };
    *replaced = ptr::null_mut();
    if id.is_missing() {
        return false;
    }
    match registry.add(unsafe { id.bytes() }, moonlight, owner, Instant::now()) {
        Ok(previous) => {
            if let Some(previous) = previous {
                *replaced = previous.owner.into_raw();
            }
            true
        }
        Err(()) => false,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_find(registry: &Registry, id: Text) -> *mut c_void {
    if id.is_missing() {
        return ptr::null_mut();
    }
    registry
        .pending
        .get(unsafe { id.bytes() })
        .filter(|entry| entry.expires > Instant::now())
        .and_then(|entry| entry.owner.value)
        .map_or(ptr::null_mut(), NonNull::as_ptr)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_take(registry: &mut Registry, id: Text) -> *mut c_void {
    if id.is_missing() {
        return ptr::null_mut();
    }
    registry
        .pending
        .remove(unsafe { id.bytes() })
        .map_or(ptr::null_mut(), |entry| entry.owner.into_raw())
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_pairings_take_expired(registry: &mut Registry) -> *mut c_void {
    let now = Instant::now();
    registry
        .take_if(|entry| entry.expires <= now)
        .map_or(ptr::null_mut(), |entry| entry.owner.into_raw())
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_pairings_take_moonlight(registry: &mut Registry) -> *mut c_void {
    registry
        .take_if(|entry| entry.moonlight)
        .map_or(ptr::null_mut(), |entry| entry.owner.into_raw())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pending_pairings_snapshot(
    registry: &Registry,
    output: *mut View,
    capacity: usize,
) -> usize {
    let count = registry.pending.len().min(capacity);
    if count == 0 || output.is_null() {
        return 0;
    }
    let output = unsafe { slice::from_raw_parts_mut(output, count) };
    let now = Instant::now();
    let mut filled = 0;
    for (out, entry) in output.iter_mut().zip(
        registry
            .pending
            .values()
            .filter(|entry| entry.expires > now),
    ) {
        *out = View {
            value: entry.owner.value.expect("pending pairing owner").as_ptr(),
            seconds_left: entry.expires.saturating_duration_since(now).as_secs() as u32,
        };
        filled += 1;
    }
    filled
}

#[unsafe(no_mangle)]
extern "C" fn beam_pending_pairings_clear(registry: &mut Registry) {
    registry.pending.clear();
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{
        Arc,
        atomic::{AtomicUsize, Ordering},
    };

    impl Owner {
        fn counted(counter: &Arc<AtomicUsize>) -> Self {
            unsafe extern "C" fn release(value: NonNull<c_void>) {
                let counter = unsafe { Arc::from_raw(value.cast::<AtomicUsize>().as_ptr()) };
                counter.fetch_add(1, Ordering::Relaxed);
            }
            Self {
                value: NonNull::new(Arc::into_raw(counter.clone()).cast_mut().cast()),
                release,
            }
        }
    }

    #[test]
    fn each_protocol_keeps_capacity_and_replacements_release_once() {
        let now = Instant::now();
        let drops = Arc::new(AtomicUsize::new(0));
        let mut registry = Registry::default();
        for id in 0..PER_KIND {
            assert!(
                registry
                    .add(&[id as u8], true, Owner::counted(&drops), now)
                    .unwrap()
                    .is_none()
            );
        }
        assert!(
            registry
                .add(b"extra", true, Owner::counted(&drops), now)
                .is_err()
        );
        assert!(
            registry
                .add(b"beam", false, Owner::counted(&drops), now)
                .unwrap()
                .is_none()
        );
        assert!(
            registry
                .add(&[0], true, Owner::counted(&drops), now)
                .unwrap()
                .is_some()
        );
        assert_eq!(drops.load(Ordering::Relaxed), 2);
        drop(registry);
        assert_eq!(drops.load(Ordering::Relaxed), PER_KIND + 3);
    }

    #[test]
    fn expired_entries_are_released_at_their_own_deadlines() {
        let now = Instant::now();
        let drops = Arc::new(AtomicUsize::new(0));
        let mut registry = Registry::default();
        registry
            .add(b"older", false, Owner::counted(&drops), now)
            .unwrap();
        registry
            .add(
                b"later",
                true,
                Owner::counted(&drops),
                now + Duration::from_secs(1),
            )
            .unwrap();
        let deadline = now + LIFETIME;
        let expired = registry.take_if(|entry| entry.expires <= deadline).unwrap();
        assert!(!expired.moonlight);
        drop(expired);
        assert!(
            registry
                .take_if(|entry| entry.expires <= deadline)
                .is_none()
        );
        assert_eq!(drops.load(Ordering::Relaxed), 1);
        drop(registry);
        assert_eq!(drops.load(Ordering::Relaxed), 2);
    }
}
