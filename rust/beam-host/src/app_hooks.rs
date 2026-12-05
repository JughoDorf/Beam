use std::{collections::VecDeque, ffi::c_void, ptr::NonNull, sync::Mutex, thread};

#[derive(Clone, Copy)]
#[repr(C)]
struct Operations {
    run: unsafe extern "C" fn(*mut c_void, usize) -> bool,
    release: unsafe extern "C" fn(*mut c_void),
}

struct Job {
    context: NonNull<c_void>,
    operations: Operations,
    count: usize,
    generation: u64,
}

// The native snapshot is exclusively owned by this job. Once scheduled, only
// the worker runs its commands. The release operation may run on either thread.
unsafe impl Send for Job {}

impl Drop for Job {
    fn drop(&mut self) {
        unsafe { (self.operations.release)(self.context.as_ptr()) };
    }
}

struct Queue {
    pending: VecDeque<Job>,
    worker_running: bool,
    accepting: bool,
    generation: u64,
}

static HOOKS: Mutex<Queue> = Mutex::new(Queue {
    pending: VecDeque::new(),
    worker_running: false,
    accepting: false,
    generation: 1,
});

#[unsafe(no_mangle)]
extern "C" fn beam_app_hooks_reset(accepting: bool) {
    let pending = {
        let mut queue = HOOKS.lock().expect("application hooks");
        queue.accepting = accepting;
        queue.generation = queue.generation.wrapping_add(1).max(1);
        std::mem::take(&mut queue.pending)
    };
    drop(pending);
}

#[unsafe(no_mangle)]
extern "C" fn beam_app_hooks_generation() -> u64 {
    let queue = HOOKS.lock().expect("application hooks");
    if queue.accepting { queue.generation } else { 0 }
}

/// Transfers the platform snapshot even if shutdown invalidates this generation.
#[unsafe(no_mangle)]
extern "C" fn beam_app_hooks_submit(
    context: NonNull<c_void>,
    operations: &Operations,
    count: usize,
    generation: u64,
) -> bool {
    let job = Job {
        context,
        operations: *operations,
        count,
        generation,
    };
    let mut queue = HOOKS.lock().expect("application hooks");
    if !queue.accepting || generation != queue.generation {
        return false;
    }
    if !queue.worker_running {
        if thread::Builder::new()
            .name("Beam app commands".into())
            .spawn(drain)
            .is_err()
        {
            return false;
        }
        queue.worker_running = true;
    }
    queue.pending.push_back(job);
    true
}

fn drain() {
    loop {
        let job = {
            let mut queue = HOOKS.lock().expect("application hooks");
            let Some(job) = queue.pending.pop_front() else {
                queue.worker_running = false;
                return;
            };
            job
        };
        for index in 0..job.count {
            if beam_app_hooks_generation() != job.generation
                || !unsafe { (job.operations.run)(job.context.as_ptr(), index) }
            {
                break;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{sync::mpsc, time::Duration};

    #[derive(Debug, PartialEq, Eq)]
    enum Event {
        Run(u8, usize),
        Release(u8),
    }

    struct Context {
        id: u8,
        events: mpsc::Sender<Event>,
        block: Option<mpsc::Receiver<()>>,
    }

    unsafe extern "C" fn run(context: *mut c_void, index: usize) -> bool {
        let context = unsafe { &mut *context.cast::<Context>() };
        let _ = context.events.send(Event::Run(context.id, index));
        context
            .block
            .take()
            .is_none_or(|block| block.recv_timeout(Duration::from_secs(3)).is_ok())
    }

    unsafe extern "C" fn release(context: *mut c_void) {
        let context = unsafe { Box::from_raw(context.cast::<Context>()) };
        let _ = context.events.send(Event::Release(context.id));
    }

    #[test]
    fn hooks_run_in_order_and_closing_discards_pending_stages() {
        const OPERATIONS: Operations = Operations { run, release };
        let (sender, events) = mpsc::channel();
        let next_event = || events.recv_timeout(Duration::from_secs(2)).unwrap();
        let submit = |id, count, block| {
            let context = Box::new(Context {
                id,
                events: sender.clone(),
                block,
            });
            let context = NonNull::new(Box::into_raw(context).cast()).unwrap();
            assert!(beam_app_hooks_submit(
                context,
                &OPERATIONS,
                count,
                beam_app_hooks_generation()
            ));
        };
        beam_app_hooks_reset(true);
        let (unblock, block) = mpsc::channel();
        submit(1, 2, Some(block));
        assert_eq!(next_event(), Event::Run(1, 0));
        submit(2, 1, None);
        unblock.send(()).unwrap();
        assert_eq!(next_event(), Event::Run(1, 1));
        assert_eq!(next_event(), Event::Release(1));
        assert_eq!(next_event(), Event::Run(2, 0));
        assert_eq!(next_event(), Event::Release(2));

        let (unblock, block) = mpsc::channel();
        submit(3, 2, Some(block));
        assert_eq!(next_event(), Event::Run(3, 0));
        submit(4, 1, None);
        beam_app_hooks_reset(false);
        assert_eq!(next_event(), Event::Release(4));
        beam_app_hooks_reset(true);
        submit(5, 1, None);
        unblock.send(()).unwrap();
        assert_eq!(next_event(), Event::Release(3));
        assert_eq!(next_event(), Event::Run(5, 0));
        assert_eq!(next_event(), Event::Release(5));
        beam_app_hooks_reset(false);
    }
}
