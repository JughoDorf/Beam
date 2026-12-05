use std::{
    collections::VecDeque,
    ffi::c_void,
    sync::{Condvar, Mutex},
};

const CAPACITY: usize = 32;
const VIDEO_PER_STREAM: usize = 3;
type Release = extern "C" fn(*mut c_void);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
struct Packet {
    owner: usize,
    data: usize,
    len: usize,
}

struct State {
    pending: VecDeque<Packet>,
    active: Option<usize>,
    waiting_for_active: bool,
    stopped: bool,
}

struct MediaQueue {
    state: Mutex<State>,
    ready: Condvar,
    idle: Condvar,
    release: Release,
    video: bool,
}

impl MediaQueue {
    fn new(release: Release) -> Self {
        Self::with_video(release, false)
    }

    fn with_video(release: Release, video: bool) -> Self {
        Self {
            state: Mutex::new(State {
                pending: VecDeque::with_capacity(CAPACITY),
                active: None,
                waiting_for_active: false,
                stopped: false,
            }),
            ready: Condvar::new(),
            idle: Condvar::new(),
            release,
            video,
        }
    }

    fn discard(&self, packets: impl IntoIterator<Item = Packet>) {
        for packet in packets {
            (self.release)(std::ptr::with_exposed_provenance_mut(packet.data));
        }
    }

    fn push(&self, packet: Packet) {
        let mut state = self.state.lock().unwrap();
        if state.stopped {
            drop(state);
            self.discard([packet]);
            return;
        }
        if self.video {
            let same_owner = |queued: &Packet| queued.owner == packet.owner;
            let owner_depth = state
                .pending
                .iter()
                .filter(|queued| same_owner(queued))
                .count();
            let full = state.pending.len() == CAPACITY;
            let discarded = if owner_depth >= VIDEO_PER_STREAM || full {
                let Some(index) = state.pending.iter().position(same_owner) else {
                    // This stream must not evict other streams' reference frames.
                    drop(state);
                    self.discard([packet]);
                    return;
                };
                state.pending.remove(index)
            } else {
                None
            };
            state.pending.push_back(packet);
            drop(state);
            self.ready.notify_one();
            self.discard(discarded);
            return;
        }
        let discarded: Vec<_> = if state.pending.len() == CAPACITY {
            state.pending.drain(..).collect()
        } else {
            Vec::new()
        };
        state.pending.push_back(packet);
        drop(state);
        self.ready.notify_one();
        self.discard(discarded);
    }

    fn pop(&self) -> Option<Packet> {
        let mut state = self
            .ready
            .wait_while(self.state.lock().unwrap(), |state| {
                state.pending.is_empty() && !state.stopped
            })
            .unwrap();
        if state.stopped {
            return None;
        }
        debug_assert!(state.active.is_none());
        let packet = state.pending.pop_front()?;
        state.active = Some(packet.owner);
        Some(packet)
    }

    fn complete(&self) {
        let mut state = self.state.lock().unwrap();
        debug_assert!(state.active.is_some());
        state.active = None;
        if std::mem::take(&mut state.waiting_for_active) {
            self.idle.notify_all();
        }
    }

    fn retire(&self, owner: usize) {
        let mut state = self.state.lock().unwrap();
        let mut discarded = Vec::new();
        state.pending.retain(|packet| {
            if packet.owner == owner {
                discarded.push(*packet);
                false
            } else {
                true
            }
        });
        // The caller joins this owner's producers before retiring it. A
        // frame currently borrowed by the consumer must be released too.
        if state.active == Some(owner) {
            state.waiting_for_active = true;
            state = self
                .idle
                .wait_while(state, |state| state.active == Some(owner))
                .unwrap();
        }
        drop(state);
        self.discard(discarded);
    }

    fn stop(&self) {
        let mut state = self.state.lock().unwrap();
        state.stopped = true;
        let pending = std::mem::take(&mut state.pending);
        drop(state);
        self.ready.notify_all();
        self.discard(pending);
    }
}

impl Drop for MediaQueue {
    fn drop(&mut self) {
        debug_assert!(self.state.get_mut().unwrap().active.is_none());
        self.stop();
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_create(release: Release) -> *mut MediaQueue {
    Box::into_raw(Box::new(MediaQueue::new(release)))
}

#[unsafe(no_mangle)]
extern "C" fn beam_video_queue_create(release: Release) -> *mut MediaQueue {
    Box::into_raw(Box::new(MediaQueue::with_video(release, true)))
}

/// The handle is live and all producers and the consumer have finished.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_media_queue_free(queue: *mut MediaQueue) {
    drop(unsafe { Box::from_raw(queue) });
}

/// Transfers one packet. The native callback releases it if it is discarded.
#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_push(queue: &MediaQueue, owner: usize, data: usize, len: usize) {
    queue.push(Packet { owner, data, len });
}

/// One consumer takes ownership and calls `complete` after freeing the data.
#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_pop(queue: &MediaQueue, packet: &mut Packet) -> bool {
    let Some(ready) = queue.pop() else {
        return false;
    };
    *packet = ready;
    true
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_complete(queue: &MediaQueue) {
    queue.complete();
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_retire(queue: &MediaQueue, owner: usize) {
    queue.retire(owner);
}

#[unsafe(no_mangle)]
extern "C" fn beam_media_queue_stop(queue: &MediaQueue) {
    queue.stop();
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{sync::mpsc, thread, time::Duration};

    extern "C" fn release_noop(_: *mut c_void) {}

    #[test]
    fn video_drops_only_the_overloaded_streams_oldest_pending_frame() {
        let queue = MediaQueue::with_video(release_noop, true);
        queue.push(packet(2, 20));
        for id in 1..=4 {
            queue.push(packet(1, id));
        }
        for expected in [packet(2, 20), packet(1, 2), packet(1, 3), packet(1, 4)] {
            assert_eq!(queue.pop(), Some(expected));
            queue.complete();
        }
    }

    fn packet(owner: usize, data: usize) -> Packet {
        Packet {
            owner,
            data,
            len: 0,
        }
    }

    #[test]
    fn retains_other_channels_and_waits_only_for_in_flight_owner() {
        let queue = MediaQueue::new(release_noop);
        queue.push(packet(1, 1));
        queue.push(packet(2, 2));
        queue.push(packet(1, 3));
        queue.push(packet(2, 4));
        assert_eq!(queue.pop(), Some(packet(1, 1)));
        let (done, observed) = mpsc::channel();

        thread::scope(|scope| {
            scope.spawn(|| {
                queue.retire(1);
                done.send(()).unwrap();
            });
            let timeout = std::time::Instant::now() + Duration::from_secs(2);
            loop {
                if queue.state.lock().unwrap().waiting_for_active {
                    break;
                }
                assert!(std::time::Instant::now() < timeout);
                thread::yield_now();
            }
            assert!(observed.try_recv().is_err());
            queue.complete();
            assert_eq!(queue.pop(), Some(packet(2, 2)));
            observed.recv_timeout(Duration::from_secs(2)).unwrap();
            queue.complete();
            assert_eq!(queue.pop(), Some(packet(2, 4)));
            queue.complete();
        });
    }

    #[test]
    fn keeps_current_packet_on_overflow_and_stops_the_consumer() {
        let queue = MediaQueue::new(release_noop);
        for index in 0..CAPACITY {
            queue.push(packet(1, index));
        }
        queue.push(packet(2, CAPACITY));
        assert_eq!(queue.pop(), Some(packet(2, CAPACITY)));
        queue.complete();
        thread::scope(|scope| {
            let consumer = scope.spawn(|| queue.pop());
            queue.stop();
            assert_eq!(consumer.join().unwrap(), None);
        });
    }
}
