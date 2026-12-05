use std::{
    ffi::c_void,
    ptr::NonNull,
    sync::{Arc, Condvar, Mutex},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

type Run = extern "C" fn(NonNull<c_void>) -> bool;
type Release = extern "C" fn(NonNull<c_void>);

struct Job {
    context: NonNull<c_void>,
    run: Run,
    release: Release,
    interval: Duration,
    due: Instant,
}

// The native job owns its callback state and permits serialized calls and
// destruction on either the scheduling thread or the worker.
unsafe impl Send for Job {}

impl Drop for Job {
    fn drop(&mut self) {
        (self.release)(self.context);
    }
}

#[derive(Default)]
struct State {
    pending: Option<Job>,
    worker: Option<JoinHandle<()>>,
}

#[derive(Default)]
struct Queue {
    state: Mutex<State>,
    wake: Condvar,
}

#[derive(Default)]
struct Scheduler(Arc<Queue>);

impl Scheduler {
    fn submit(&self, mut job: Job, delay: Duration) -> bool {
        let queue = &self.0;
        let mut state = queue.state.lock().expect("display settings");
        state.pending = None;
        if delay.is_zero() && !(job.run)(job.context) {
            queue.wake.notify_all();
            return true;
        }
        job.due = Instant::now() + if delay.is_zero() { job.interval } else { delay };
        if state.worker.is_none() {
            let queue = Arc::clone(queue);
            let Ok(worker) = thread::Builder::new()
                .name("Beam display settings".into())
                .spawn(move || queue.run())
            else {
                return false;
            };
            state.worker = Some(worker);
        }
        state.pending = Some(job);
        queue.wake.notify_all();
        true
    }

    fn execute(&self, cancel: bool, action: impl FnOnce()) {
        let mut state = self.0.state.lock().expect("display settings");
        if cancel {
            state.pending = None;
            self.0.wake.notify_all();
        }
        action();
    }
}

impl Drop for Scheduler {
    fn drop(&mut self) {
        let worker = {
            let mut state = self.0.state.lock().expect("display settings");
            state.pending = None;
            self.0.wake.notify_all();
            state.worker.take()
        };
        if let Some(worker) = worker {
            let _ = worker.join();
        }
    }
}

impl Queue {
    fn run(&self) {
        let mut state = self.state.lock().expect("display settings");
        while let Some(due) = state.pending.as_ref().map(|job| job.due) {
            let delay = due.saturating_duration_since(Instant::now());
            if !delay.is_zero() {
                state = self
                    .wake
                    .wait_timeout(state, delay)
                    .expect("display settings")
                    .0;
                continue;
            }
            let mut job = state.pending.take().expect("scheduled display job");
            if (job.run)(job.context) {
                job.due = Instant::now() + job.interval;
                state.pending = Some(job);
            }
        }
        state.worker = None;
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_display_retry_create() -> *mut Scheduler {
    Box::into_raw(Box::new(Scheduler::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_retry_destroy(scheduler: *mut Scheduler) {
    drop(unsafe { Box::from_raw(scheduler) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_display_retry_schedule(
    scheduler: &Scheduler,
    context: NonNull<c_void>,
    run: Run,
    release: Release,
    delay_ms: u32,
    interval_ms: u32,
) -> bool {
    scheduler.submit(
        Job {
            context,
            run,
            release,
            interval: Duration::from_millis(u64::from(interval_ms.max(1))),
            due: Instant::now(),
        },
        Duration::from_millis(u64::from(delay_ms)),
    )
}

#[unsafe(no_mangle)]
extern "C" fn beam_display_retry_execute(
    scheduler: &Scheduler,
    cancel: bool,
    context: *mut c_void,
    run: extern "C" fn(*mut c_void),
) {
    scheduler.execute(cancel, || run(context));
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc;

    #[derive(Debug, PartialEq, Eq)]
    enum Event {
        Run(&'static str),
        Drop(&'static str),
    }

    struct Context {
        name: &'static str,
        events: mpsc::Sender<Event>,
        retry: bool,
    }

    extern "C" fn run(context: NonNull<c_void>) -> bool {
        let context = unsafe { &mut *context.cast::<Context>().as_ptr() };
        let _ = context.events.send(Event::Run(context.name));
        std::mem::take(&mut context.retry)
    }

    extern "C" fn release(context: NonNull<c_void>) {
        let context = unsafe { Box::from_raw(context.cast::<Context>().as_ptr()) };
        let _ = context.events.send(Event::Drop(context.name));
    }

    fn schedule(
        scheduler: &Scheduler,
        events: &mpsc::Sender<Event>,
        name: &'static str,
        delay: u32,
        retry: bool,
    ) {
        let context = Box::new(Context {
            name,
            events: events.clone(),
            retry,
        });
        let context = NonNull::from(Box::leak(context)).cast();
        assert!(beam_display_retry_schedule(
            scheduler, context, run, release, delay, 60_000
        ));
    }

    #[test]
    fn new_configuration_replaces_the_waiting_restore() {
        let scheduler = Scheduler::default();
        let (sender, events) = mpsc::channel();
        schedule(&scheduler, &sender, "restore", 60_000, false);
        schedule(&scheduler, &sender, "apply", 0, false);
        let next = || events.recv_timeout(Duration::from_secs(2)).unwrap();
        assert_eq!(next(), Event::Drop("restore"));
        assert_eq!(next(), Event::Run("apply"));
        assert_eq!(next(), Event::Drop("apply"));
        drop(scheduler);
        assert!(events.try_recv().is_err());
    }

    #[test]
    fn immediate_restore_cancels_the_retry_of_an_already_attempted_apply() {
        let scheduler = Scheduler::default();
        let (sender, events) = mpsc::channel();
        schedule(&scheduler, &sender, "apply", 1, true);
        assert_eq!(
            events.recv_timeout(Duration::from_secs(2)).unwrap(),
            Event::Run("apply")
        );
        scheduler.execute(true, || sender.send(Event::Run("restore now")).unwrap());
        assert_eq!(
            events.recv_timeout(Duration::from_secs(2)).unwrap(),
            Event::Drop("apply")
        );
        assert_eq!(
            events.recv_timeout(Duration::from_secs(2)).unwrap(),
            Event::Run("restore now")
        );
        drop(scheduler);
        assert!(events.try_recv().is_err());
    }

    #[test]
    fn a_temporary_failure_is_retried_and_success_releases_the_job() {
        let scheduler = Scheduler::default();
        let (sender, events) = mpsc::channel();
        let context = Box::new(Context {
            name: "apply",
            events: sender,
            retry: true,
        });
        let context = NonNull::from(Box::leak(context)).cast();
        assert!(beam_display_retry_schedule(
            &scheduler, context, run, release, 0, 5
        ));
        let next = || events.recv_timeout(Duration::from_secs(2)).unwrap();
        assert_eq!(next(), Event::Run("apply"));
        assert_eq!(next(), Event::Run("apply"));
        assert_eq!(next(), Event::Drop("apply"));
        assert!(events.try_recv().is_err());
    }
}
