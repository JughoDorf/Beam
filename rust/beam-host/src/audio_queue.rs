use std::{
    ptr, slice,
    sync::{Condvar, Mutex},
};

const BLOCKS: usize = 30;
const MAX_SAMPLES: usize = 2880 * 8;

struct PcmQueue {
    block_size: usize,
    state: Mutex<State>,
    ready: Condvar,
}

struct State {
    samples: Box<[f32]>,
    head: usize,
    pending: usize,
    discarded: usize,
    stopped: bool,
}

impl PcmQueue {
    fn new(block_size: usize) -> Self {
        Self {
            block_size,
            state: Mutex::new(State {
                samples: vec![0.0; BLOCKS * block_size].into_boxed_slice(),
                head: 0,
                pending: 0,
                discarded: 0,
                stopped: false,
            }),
            ready: Condvar::new(),
        }
    }

    fn push(&self, pcm: &[f32]) -> bool {
        let mut state = self.state.lock().unwrap();
        if state.stopped {
            return false;
        }
        if state.pending == BLOCKS {
            // Match the legacy queue: discard the backlog and resume with
            // current audio when the encoder cannot keep up.
            state.discarded = state.discarded.saturating_add(state.pending);
            state.pending = 0;
        }
        let offset = (state.head + state.pending) % BLOCKS * self.block_size;
        state.samples[offset..offset + self.block_size].copy_from_slice(pcm);
        state.pending += 1;
        drop(state);
        self.ready.notify_one();
        true
    }

    fn pop(&self, pcm: &mut [f32]) -> bool {
        let mut state = self
            .ready
            .wait_while(self.state.lock().unwrap(), |state| {
                state.pending == 0 && !state.stopped
            })
            .unwrap();
        if state.stopped {
            return false;
        }
        let offset = state.head * self.block_size;
        pcm.copy_from_slice(&state.samples[offset..offset + self.block_size]);
        state.head = (state.head + 1) % BLOCKS;
        state.pending -= 1;
        true
    }

    fn stop(&self) -> usize {
        let mut state = self.state.lock().unwrap();
        state.stopped = true;
        let discarded = state.discarded;
        drop(state);
        self.ready.notify_all();
        discarded
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_pcm_queue_create(block_size: usize) -> *mut PcmQueue {
    if !(1..=MAX_SAMPLES).contains(&block_size) {
        return ptr::null_mut();
    }
    Box::into_raw(Box::new(PcmQueue::new(block_size)))
}

/// The live queue and PCM buffer of `count` samples remain valid during this call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pcm_queue_push(queue: &PcmQueue, pcm: *const f32, count: usize) -> bool {
    if pcm.is_null() || count != queue.block_size {
        return false;
    }
    queue.push(unsafe { slice::from_raw_parts(pcm, count) })
}

/// The destination contains `count` writable samples until this call returns.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pcm_queue_pop(queue: &PcmQueue, pcm: *mut f32, count: usize) -> bool {
    if pcm.is_null() || count != queue.block_size {
        return false;
    }
    queue.pop(unsafe { slice::from_raw_parts_mut(pcm, count) })
}

#[unsafe(no_mangle)]
extern "C" fn beam_pcm_queue_stop(queue: &PcmQueue) -> usize {
    queue.stop()
}

/// The producer and consumer have finished using the queue.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pcm_queue_free(queue: *mut PcmQueue) {
    drop(unsafe { Box::from_raw(queue) });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preserves_order_across_wrap() {
        let queue = PcmQueue::new(2);
        let mut block = [0.0; 2];
        for _ in 0..BLOCKS * 2 {
            assert!(queue.push(&[1.0, 2.0]));
            assert!(queue.push(&[3.0, 4.0]));
            assert!(queue.pop(&mut block));
            assert_eq!(block, [1.0, 2.0]);
            assert!(queue.pop(&mut block));
            assert_eq!(block, [3.0, 4.0]);
        }
        assert_eq!(queue.stop(), 0);
    }

    #[test]
    fn reports_backlog_discard_and_keeps_current_audio() {
        let queue = PcmQueue::new(1);
        for _ in 0..BLOCKS {
            assert!(queue.push(&[1.0]));
        }
        assert!(queue.push(&[2.0]));
        let mut block = [0.0];
        assert!(queue.pop(&mut block));
        assert_eq!(block, [2.0]);
        assert_eq!(queue.stop(), BLOCKS);
        assert!(!queue.push(&[3.0]));
        assert!(!queue.pop(&mut block));
    }

    #[test]
    fn stops_a_consumer_waiting_for_capture() {
        let queue = PcmQueue::new(1);
        std::thread::scope(|thread| {
            let consumer = thread.spawn(|| queue.pop(&mut [0.0]));
            assert_eq!(queue.stop(), 0);
            assert!(!consumer.join().unwrap());
        });
    }
}
