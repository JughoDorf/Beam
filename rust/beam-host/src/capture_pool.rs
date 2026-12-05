use std::{ffi::c_void, ptr};

const CAPACITY: usize = 12;
const MASK: u16 = (1 << CAPACITY) - 1;
const RETAIN_MS: u64 = 3_000;

#[derive(Clone, Copy)]
#[repr(C)]
struct Operations {
    allocate: unsafe extern "C" fn(*mut c_void) -> *mut c_void,
    busy: unsafe extern "C" fn(*const *mut c_void, usize) -> u16,
    release: unsafe extern "C" fn(*mut c_void),
}

struct Pool {
    operations: Operations,
    slots: [*mut c_void; CAPACITY],
    allocated: u16,
    recent: [usize; CAPACITY],
    demand: [Option<u64>; CAPACITY + 1],
}

impl Pool {
    fn new(operations: Operations) -> Self {
        Self {
            operations,
            slots: [ptr::null_mut(); CAPACITY],
            allocated: 0,
            recent: std::array::from_fn(|index| index),
            demand: [None; CAPACITY + 1],
        }
    }

    fn release(&mut self, slot: usize) {
        let frame = std::mem::replace(&mut self.slots[slot], ptr::null_mut());
        self.allocated &= !(1 << slot);
        unsafe { (self.operations.release)(frame) };
    }

    fn clear(&mut self) {
        for slot in 0..CAPACITY {
            if self.allocated & (1 << slot) != 0 {
                self.release(slot);
            }
        }
        self.recent = std::array::from_fn(|index| index);
        self.demand.fill(None);
    }

    fn acquire(&mut self, allocator: *mut c_void, now: u64) -> *mut c_void {
        let busy = if self.allocated == 0 {
            0
        } else {
            (unsafe { (self.operations.busy)(self.slots.as_ptr(), CAPACITY) }) & self.allocated
        };
        let mut available = self.allocated & !busy;
        if available == 0 {
            available = MASK & !self.allocated;
        }
        if available == 0 {
            return ptr::null_mut();
        }
        let Some(position) = self
            .recent
            .iter()
            .position(|&slot| available & (1 << slot) != 0)
        else {
            return ptr::null_mut();
        };
        let slot = self.recent[position];
        let bit = 1 << slot;
        if self.allocated & bit == 0 {
            let frame = unsafe { (self.operations.allocate)(allocator) };
            if frame.is_null() {
                return ptr::null_mut();
            }
            self.slots[slot] = frame;
            self.allocated |= bit;
        }
        self.recent[..=position].rotate_right(1);
        // The native caller will take a new reference to the selected frame.
        // Count that reference before trimming any cached surfaces.
        self.trim(busy | bit, now);
        self.slots[slot]
    }

    fn trim(&mut self, busy: u16, now: u64) {
        let used = busy.count_ones() as usize;
        self.demand[used] = Some(now);
        let target = (used..=CAPACITY)
            .rev()
            .find(|&count| {
                self.demand[count].is_some_and(|last| now.saturating_sub(last) < RETAIN_MS)
            })
            .unwrap_or(used);
        let mut excess = (self.allocated.count_ones() as usize).saturating_sub(target);
        if excess == 0 {
            return;
        }
        for position in (0..CAPACITY).rev() {
            let slot = self.recent[position];
            if (self.allocated & !busy) & (1 << slot) == 0 {
                continue;
            }
            self.release(slot);
            excess -= 1;
            if excess == 0 {
                break;
            }
        }
        self.demand[target + 1..].fill(None);
    }
}

impl Drop for Pool {
    fn drop(&mut self) {
        self.clear();
    }
}

/// One pool belongs to one native capture thread. Only the callbacks
/// manipulate platform frame objects. They never unwind across this ABI.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_pool_create(operations: &Operations) -> *mut Pool {
    Box::into_raw(Box::new(Pool::new(*operations)))
}

/// The returned handle is immediately cloned by the native owner, before the
/// next pool call. The pool keeps its anchor until that clone is released.
#[unsafe(no_mangle)]
extern "C" fn beam_capture_pool_acquire(
    pool: &mut Pool,
    allocator: *mut c_void,
    now_ms: u64,
) -> *mut c_void {
    pool.acquire(allocator, now_ms)
}

#[unsafe(no_mangle)]
extern "C" fn beam_capture_pool_clear(pool: &mut Pool) {
    pool.clear();
}

/// The handle was returned by beam_capture_pool_create and has no users.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_capture_pool_destroy(pool: *mut Pool) {
    drop(unsafe { Box::from_raw(pool) });
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    #[derive(Default)]
    struct Allocator {
        next: usize,
        fail: bool,
    }

    unsafe extern "C" fn allocate(context: *mut c_void) -> *mut c_void {
        let context = unsafe { &mut *context.cast::<Allocator>() };
        if context.fail {
            return ptr::null_mut();
        }
        let next = context.next;
        context.next += 1;
        Box::into_raw(Box::new(Arc::new(next))).cast()
    }

    unsafe extern "C" fn busy(slots: *const *mut c_void, count: usize) -> u16 {
        let slots = unsafe { std::slice::from_raw_parts(slots, count) };
        slots.iter().enumerate().fold(0, |mask, (index, &slot)| {
            let frame = unsafe { slot.cast::<Arc<usize>>().as_ref() };
            mask | (u16::from(frame.is_some_and(|frame| Arc::strong_count(frame) > 1)) << index)
        })
    }

    unsafe extern "C" fn release(frame: *mut c_void) {
        drop(unsafe { Box::from_raw(frame.cast::<Arc<usize>>()) });
    }

    const OPS: Operations = Operations {
        allocate,
        busy,
        release,
    };

    fn frame(pool: &mut Pool, allocator: &mut Allocator, now: u64) -> Option<Arc<usize>> {
        let pointer = pool.acquire(ptr::from_mut(allocator).cast(), now);
        unsafe { pointer.cast::<Arc<usize>>().as_ref() }.cloned()
    }

    #[test]
    fn reuses_the_most_recent_free_surface_without_touching_a_held_one() {
        let mut pool = Pool::new(OPS);
        let mut allocator = Allocator::default();
        let mut batch = (0..CAPACITY)
            .map(|_| frame(&mut pool, &mut allocator, 0).unwrap())
            .collect::<Vec<_>>();
        assert!(frame(&mut pool, &mut allocator, 10).is_none());
        drop(batch.remove(0));
        drop(batch.pop());
        assert_eq!(*frame(&mut pool, &mut allocator, 10).unwrap(), CAPACITY - 1);
        assert_eq!(allocator.next, CAPACITY);
        assert_eq!(batch[0].as_ref(), &1);
    }

    #[test]
    fn trims_after_recent_demand_expires_and_reopen_keeps_external_references_live() {
        let mut pool = Pool::new(OPS);
        let mut allocator = Allocator::default();
        let mut held = (0..5)
            .map(|_| frame(&mut pool, &mut allocator, 10).unwrap())
            .collect::<Vec<_>>();
        held.truncate(1);
        drop(frame(&mut pool, &mut allocator, 3009).unwrap());
        assert_eq!(pool.allocated.count_ones(), 5);
        let latest = frame(&mut pool, &mut allocator, 3010).unwrap();
        assert_eq!(pool.allocated.count_ones(), 2);
        assert_eq!(*latest, 4);
        pool.clear();
        assert_eq!(pool.allocated, 0);
        assert_eq!(*held[0], 0);
        assert_eq!(Arc::strong_count(&latest), 1);
        assert_eq!(*frame(&mut pool, &mut allocator, 3010).unwrap(), 5);
    }

    #[test]
    fn failed_platform_allocation_leaves_the_slot_available() {
        let mut pool = Pool::new(OPS);
        let mut allocator = Allocator {
            fail: true,
            ..Allocator::default()
        };
        assert!(frame(&mut pool, &mut allocator, 0).is_none());
        assert_eq!(pool.allocated, 0);
        allocator.fail = false;
        assert_eq!(*frame(&mut pool, &mut allocator, 1).unwrap(), 0);
    }
}
