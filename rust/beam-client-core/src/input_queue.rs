use std::collections::VecDeque;

pub const MAX_PENDING: usize = 150;
pub const MOTION_LIMIT: usize = MAX_PENDING - 32;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Admission {
    Merged,
    DropMotion,
    Full,
    Queue { discarded_motion: bool },
}

/// Adjacent pointer deltas may coalesce. Reliable input transitions keep their
/// order and can reclaim an older motion slot when the queue is saturated.
pub fn admission<T, E>(
    events: &mut VecDeque<T>,
    event: &E,
    merge: impl FnOnce(&mut T, &E) -> bool,
    queued_motion: impl Fn(&T) -> bool,
    new_motion: impl FnOnce(&E) -> bool,
) -> Admission {
    if events.back_mut().is_some_and(|last| merge(last, event)) {
        return Admission::Merged;
    }
    if events.len() >= MOTION_LIMIT && new_motion(event) {
        return Admission::DropMotion;
    }
    let discarded_motion = if events.len() >= MAX_PENDING {
        let Some(index) = events.iter().position(queued_motion) else {
            return Admission::Full;
        };
        events.remove(index);
        true
    } else {
        false
    };
    Admission::Queue { discarded_motion }
}
