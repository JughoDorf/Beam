use std::{
    collections::{BTreeSet, HashMap, HashSet},
    ffi::{c_char, c_void},
    ptr,
    sync::{
        Arc, Mutex,
        atomic::{AtomicU32, Ordering},
        mpsc::{self, RecvTimeoutError},
    },
    thread::{self, JoinHandle},
    time::Duration,
};

use crate::{
    audio_devices::{Devices, endpoint_id, session_owners},
    process_snapshot::{Process, Reader},
    server_info::Text,
};

fn valid_text(text: &str) -> bool {
    !text
        .bytes()
        .any(|b| b < 32 || b == 127 || b"/\\:;=\"<>|*?#".contains(&b))
}

fn valid_app(name: &str) -> bool {
    name.len() > 4
        && name.len() <= 128
        && name.as_bytes()[name.len() - 4..].eq_ignore_ascii_case(b".exe")
        && !name.starts_with(' ')
        && !name.ends_with(' ')
        && valid_text(name)
}

fn valid_endpoint(id: &str) -> bool {
    (16..=256).contains(&id.len()) && id.starts_with("{0.0.0.") && valid_text(id)
}

struct Tree<'a> {
    processes: HashMap<u32, &'a Process>,
    roots: Vec<&'a Process>,
}

impl<'a> Tree<'a> {
    fn new(processes: &'a [Process], app: &str) -> Self {
        let by_pid: HashMap<_, _> = processes
            .iter()
            .map(|process| (process.id, process))
            .collect();
        let roots = processes
            .iter()
            .filter(|p| p.executable.eq_ignore_ascii_case(app))
            .filter(|p| {
                !by_pid.get(&p.parent).is_some_and(|parent| {
                    parent.id != p.id
                        && parent.created < p.created
                        && parent.executable.eq_ignore_ascii_case(app)
                })
            })
            .collect();
        Self {
            processes: by_pid,
            roots,
        }
    }

    fn owns(&self, root: &Process, mut id: u32) -> bool {
        for _ in 0..64 {
            let Some(process) = self.processes.get(&id) else {
                return false;
            };
            if process.id == root.id {
                return process.created == root.created;
            }
            let Some(parent) = self.processes.get(&process.parent) else {
                return false;
            };
            if parent.id == id || parent.created >= process.created {
                return false;
            }
            id = parent.id;
        }
        false
    }

    fn choice(&self, previous: Choice, owners: impl FnOnce() -> Option<HashSet<u32>>) -> Choice {
        if self.roots.iter().any(|process| process.created == 0) {
            return Choice::BLOCKED;
        }
        let first = match &self.roots[..] {
            [] => return Choice::default(),
            [only] => return Choice::from_process(only),
            [first, ..] => *first,
        };
        let Some(owners) = owners() else {
            return Choice::BLOCKED;
        };
        let mut playing = self
            .roots
            .iter()
            .filter(|root| owners.iter().any(|id| self.owns(root, *id)));
        if let Some(root) = playing.next() {
            return if playing.next().is_some() {
                Choice::BLOCKED
            } else {
                Choice::from_process(root)
            };
        }
        self.roots
            .iter()
            .map(|root| Choice::from_process(root))
            .find(|target| *target == previous)
            .unwrap_or_else(|| Choice::from_process(first))
    }

    fn routed(&self, owners: HashSet<u32>) -> Route {
        for root in &self.roots {
            if root.created == 0 {
                return Route::Unavailable;
            }
            if owners.iter().any(|id| self.owns(root, *id)) {
                return Route::AppOnCapture;
            }
        }
        Route::Ready
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Choice {
    pid: u32,
    created: u64,
    blocked: bool,
}

impl Choice {
    const BLOCKED: Self = Self {
        pid: 0,
        created: 0,
        blocked: true,
    };

    fn from_process(process: &Process) -> Self {
        Self {
            pid: process.id,
            created: process.created,
            blocked: false,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
enum Route {
    Ready = 0,
    WrongDevice = 1,
    AppOnCapture = 2,
    Unavailable = 3,
}

fn inspect(app: &str, capture: &str, reader: &mut Reader) -> Route {
    let Ok(devices) = Devices::open() else {
        return Route::Unavailable;
    };
    let Ok(device) = devices.current() else {
        return Route::Unavailable;
    };
    match endpoint_id(&device) {
        Ok(id) if id == capture => (),
        Ok(_) => return Route::WrongDevice,
        Err(_) => return Route::Unavailable,
    }
    let Some(processes) = reader.read() else {
        return Route::Unavailable;
    };
    let Ok(owners) = session_owners(&device) else {
        return Route::Unavailable;
    };
    Tree::new(&processes, app).routed(owners)
}

struct Poller {
    stop: mpsc::Sender<()>,
    worker: Option<JoinHandle<()>>,
}

impl Poller {
    fn start(interval: Duration, mut poll: impl FnMut() + Send + 'static) -> Option<Self> {
        let (stop, signal) = mpsc::channel();
        let worker = thread::Builder::new()
            .name("Beam audio monitor".into())
            .spawn(move || {
                poll();
                while signal.recv_timeout(interval) == Err(RecvTimeoutError::Timeout) {
                    poll();
                }
            })
            .ok()?;
        Some(Self {
            stop,
            worker: Some(worker),
        })
    }
}

impl Drop for Poller {
    fn drop(&mut self) {
        let _ = self.stop.send(());
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

struct Target {
    current: Mutex<Choice>,
    generation: AtomicU32,
}

struct Watch {
    target: Arc<Target>,
    _poller: Poller,
}

fn find_target(reader: &mut Reader, app: &str, previous: Choice) -> Option<Choice> {
    let processes = reader.read()?;
    Some(Tree::new(&processes, app).choice(previous, || {
        Devices::open()
            .and_then(|devices| devices.audio_owners(true))
            .ok()
    }))
}

/// # Safety
/// Input is borrowed native UTF-8. The returned handle owns the monitor.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_watch_start(app: Text) -> *mut Watch {
    let Ok(app) = (unsafe { app.read() }) else {
        return ptr::null_mut();
    };
    if !valid_app(app) {
        return ptr::null_mut();
    }
    let app = app.to_owned();
    let mut reader = Reader::default();
    let first = find_target(&mut reader, &app, Choice::BLOCKED).unwrap_or(Choice::BLOCKED);
    let target = Arc::new(Target {
        current: Mutex::new(first),
        generation: AtomicU32::new(1),
    });
    let shared = Arc::clone(&target);
    let mut previous = first;
    let Some(poller) = Poller::start(Duration::from_secs(1), move || {
        // A transient query failure preserves the last known safe target.
        if let Some(next) = find_target(&mut reader, &app, previous)
            && next != previous
        {
            let mut current = shared.current.lock().expect("audio process selection");
            *current = next;
            previous = next;
            shared.generation.fetch_add(1, Ordering::Release);
        }
    }) else {
        return ptr::null_mut();
    };
    Box::into_raw(Box::new(Watch {
        target,
        _poller: poller,
    }))
}

/// # Safety
/// These are valid pointers, and the caller owns the generation cursor.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_watch_read(
    watch: &Watch,
    generation: &mut u32,
    choice: &mut Choice,
) -> bool {
    if *generation == watch.target.generation.load(Ordering::Acquire) {
        return false;
    }
    let current = watch
        .target
        .current
        .lock()
        .expect("audio process selection");
    *choice = *current;
    *generation = watch.target.generation.load(Ordering::Relaxed);
    true
}

/// # Safety
/// The handle has no ongoing calls and was created by beam_audio_watch_start.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_watch_close(watch: *mut Watch) {
    drop(unsafe { Box::from_raw(watch) });
}

struct RouteWatch {
    status: Arc<AtomicU32>,
    _poller: Poller,
}

/// # Safety
/// The strings have valid backing storage for the duration of the call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_route_start(app: Text, device: Text) -> *mut RouteWatch {
    let (Ok(app), Ok(device)) = (unsafe { app.read() }, unsafe { device.read() }) else {
        return ptr::null_mut();
    };
    if !valid_app(app) || !valid_endpoint(device) {
        return ptr::null_mut();
    }
    let (app, device) = (app.to_owned(), device.to_owned());
    let status = Arc::new(AtomicU32::new(Route::Unavailable as u32));
    let shared = Arc::clone(&status);
    let mut reader = Reader::default();
    let Some(poller) = Poller::start(Duration::from_millis(500), move || {
        let next = inspect(&app, &device, &mut reader);
        shared.store(next as u32, Ordering::Release);
    }) else {
        return ptr::null_mut();
    };
    Box::into_raw(Box::new(RouteWatch {
        status,
        _poller: poller,
    }))
}

/// # Safety
/// The handle is a live route monitor.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_route_read(watch: &RouteWatch) -> u32 {
    watch.status.load(Ordering::Acquire)
}

/// # Safety
/// The handle has no ongoing calls and was created by beam_audio_route_start.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_route_close(watch: *mut RouteWatch) {
    drop(unsafe { Box::from_raw(watch) });
}

/// # Safety
/// The strings have valid backing storage for the duration of the call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_route_inspect(app: Text, device: Text) -> Route {
    let (Ok(app), Ok(device)) = (unsafe { app.read() }, unsafe { device.read() }) else {
        return Route::Unavailable;
    };
    if !valid_app(app) || !valid_endpoint(device) {
        return Route::Unavailable;
    }
    inspect(app, device, &mut Reader::default())
}

type ListApp = unsafe extern "C" fn(*mut c_void, *const c_char, usize, bool);

/// # Safety
/// The callback and context must be valid for a synchronous call. Strings are
/// UTF-8 and borrowed until the callback returns.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_list_apps(visit: ListApp, context: *mut c_void) {
    let Some(processes) = Reader::default().read() else {
        return;
    };
    let owners = Devices::open()
        .and_then(|devices| devices.audio_owners(false))
        .unwrap_or_default();
    let mut apps = BTreeSet::new();
    let mut playing = BTreeSet::new();
    for process in &processes {
        if valid_app(&process.executable) {
            apps.insert(process.executable.as_str());
            if owners.contains(&process.id) {
                playing.insert(process.executable.as_str());
            }
        }
    }
    for name in apps {
        unsafe {
            visit(
                context,
                name.as_ptr().cast(),
                name.len(),
                playing.contains(name),
            )
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn process(id: u32, parent: u32, created: u64, executable: &str) -> Process {
        Process {
            id,
            parent,
            created,
            executable: executable.into(),
        }
    }

    #[test]
    fn respects_descendants_independent_instances_and_incomplete_queries() {
        let list = [
            process(2, 1, 20, "Beam.exe"),
            process(4, 1, 40, "beam.exe"),
            process(5, 4, 50, "helper.exe"),
            process(6, 4, 60, "BEAM.exe"),
        ];
        let tree = Tree::new(&list, "beam.EXE");
        let preferred = tree.choice(Choice::BLOCKED, || Some(HashSet::from([5])));
        assert_eq!(preferred, Choice::from_process(&list[1]));
        assert_eq!(tree.choice(preferred, || Some(HashSet::new())), preferred);
        assert_eq!(
            tree.choice(preferred, || Some(HashSet::from([2, 5]))),
            Choice::BLOCKED
        );
        assert_eq!(tree.choice(preferred, || None), Choice::BLOCKED);
        assert_eq!(tree.routed(HashSet::from([5])), Route::AppOnCapture);
        assert_eq!(tree.routed(HashSet::from([7])), Route::Ready);
    }

    #[test]
    fn does_not_treat_a_reused_parent_id_as_ancestry() {
        let list = [process(2, 4, 20, "Beam.exe"), process(4, 1, 40, "beam.exe")];
        let tree = Tree::new(&list, "beam.exe");
        assert_eq!(tree.roots.len(), 2);
        assert!(!tree.owns(&list[1], 2));
        assert_eq!(
            tree.choice(Choice::default(), || Some(HashSet::from([2])))
                .pid,
            2
        );
    }

    #[test]
    fn checks_names_and_endpoints_as_utf8_bytes() {
        assert!(valid_app("Тест.EXE"));
        for name in ["ééz", "x\\t.exe", "a\0.exe", "a.exe ", "a#b.exe", ".exe"] {
            assert!(!valid_app(name), "{name}");
        }
        assert!(valid_endpoint("{0.0.0.00000000}.{abc}"));
        assert!(!valid_endpoint("{0.0.0.00000000}.{abc}\nfoo=1"));
    }
}
