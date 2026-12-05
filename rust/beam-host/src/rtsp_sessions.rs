use std::{collections::BTreeMap, ffi::c_void, ptr::NonNull, sync::Mutex};

use crate::server_info::Text;

type Release = unsafe extern "C" fn(NonNull<c_void>);
type Visit = unsafe extern "C" fn(*mut c_void, NonNull<c_void>, *const u8, usize) -> bool;

#[repr(C)]
#[derive(Clone, Copy)]
struct Operations {
    release: Release,
    stopping: unsafe extern "C" fn(NonNull<c_void>) -> bool,
    retire: unsafe extern "C" fn(NonNull<c_void>),
}

struct Entry {
    owner: NonNull<c_void>,
    release: Release,
    uuid: Vec<u8>,
    channel: Vec<u8>,
}

// The native holder owns a shared_ptr to a stream session. Cloning its
// reference and releasing the holder on different threads are supported.
unsafe impl Send for Entry {}

impl Drop for Entry {
    fn drop(&mut self) {
        unsafe { (self.release)(self.owner) };
    }
}

struct Sessions {
    // A slot without an owner is being retired. Keep it in the count until
    // the native media threads have stopped and their resources are released.
    entries: Mutex<BTreeMap<usize, Option<Entry>>>,
    lifecycle: Mutex<()>,
    operations: Operations,
}

#[repr(C)]
struct Query {
    uuid: Text,
    channel: Text,
    by_channel: bool,
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_sessions_new(operations: &Operations) -> *mut Sessions {
    Box::into_raw(Box::new(Sessions {
        entries: Mutex::new(BTreeMap::new()),
        lifecycle: Mutex::new(()),
        operations: *operations,
    }))
}

/// No other caller may still access the catalog.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_sessions_free(sessions: *mut Sessions) {
    drop(unsafe { Box::from_raw(sessions) });
}

/// Consumes the native holder even if this stream is already registered.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_sessions_insert(
    sessions: &Sessions,
    id: usize,
    owner: NonNull<c_void>,
    uuid: Text,
    channel: Text,
) -> usize {
    let entry = Entry {
        owner,
        release: sessions.operations.release,
        uuid: unsafe { uuid.bytes() }.to_vec(),
        channel: unsafe { channel.bytes() }.to_vec(),
    };
    let _lifecycle = sessions.lifecycle.lock().expect("RTSP lifecycle");
    let mut entries = sessions.entries.lock().expect("RTSP sessions");
    entries.entry(id).or_insert_with(|| Some(entry));
    entries.len()
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_sessions_count(sessions: &Sessions) -> usize {
    sessions.entries.lock().expect("RTSP sessions").len()
}

/// A null query visits all live owners. An empty channel is a valid exact
/// match for legacy sessions. The visitor cannot reenter the catalog.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_sessions_visit(
    sessions: &Sessions,
    query: *const Query,
    context: *mut c_void,
    visit: Visit,
) {
    let filter = unsafe { query.as_ref() }.map(|query| {
        let uuid = unsafe { query.uuid.bytes() };
        let channel = query.by_channel.then(|| unsafe { query.channel.bytes() });
        (uuid, channel)
    });
    let entries = sessions.entries.lock().expect("RTSP sessions");
    for entry in entries.values().filter_map(Option::as_ref) {
        if filter.is_some_and(|(uuid, channel)| {
            entry.uuid != uuid || channel.is_some_and(|channel| entry.channel != channel)
        }) {
            continue;
        }
        if !unsafe { visit(context, entry.owner, entry.uuid.as_ptr(), entry.uuid.len()) } {
            break;
        }
    }
}

/// Serialize insertions and sweeps while allowing lookups and metadata reads
/// to proceed during native media shutdown.
#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_sessions_clear(sessions: &Sessions, all: bool) {
    let _lifecycle = sessions.lifecycle.lock().expect("RTSP lifecycle");
    let retiring: Vec<_> = {
        let mut entries = sessions.entries.lock().expect("RTSP sessions");
        entries
            .iter_mut()
            .filter_map(|(&id, slot)| {
                let entry = slot.as_ref()?;
                if all || unsafe { (sessions.operations.stopping)(entry.owner) } {
                    slot.take().map(|entry| (id, entry))
                } else {
                    None
                }
            })
            .collect()
    };
    for (id, entry) in retiring {
        unsafe { (sessions.operations.retire)(entry.owner) };
        drop(entry);
        sessions.entries.lock().expect("RTSP sessions").remove(&id);
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    struct Owner<'a> {
        stopping: bool,
        retired: &'a Cell<usize>,
        released: &'a Cell<usize>,
    }

    unsafe extern "C" fn release(owner: NonNull<c_void>) {
        let owner = unsafe { Box::from_raw(owner.cast::<Owner>().as_ptr()) };
        owner.released.set(owner.released.get() + 1);
    }

    unsafe extern "C" fn stopping(owner: NonNull<c_void>) -> bool {
        unsafe { owner.cast::<Owner>().as_ref().stopping }
    }

    unsafe extern "C" fn retire(owner: NonNull<c_void>) {
        let owner = unsafe { owner.cast::<Owner>().as_ref() };
        owner.retired.set(owner.retired.get() + 1);
    }

    unsafe extern "C" fn count_matches(
        output: *mut c_void,
        _: NonNull<c_void>,
        _: *const u8,
        _: usize,
    ) -> bool {
        unsafe { *output.cast::<usize>() += 1 };
        true
    }

    #[test]
    fn keeps_multiple_streams_for_one_device_until_each_is_retired() {
        let retired = Cell::new(0);
        let released = Cell::new(0);
        let with_catalog = beam_rtsp_sessions_new(&Operations {
            release,
            stopping,
            retire,
        });
        let catalog = unsafe { Box::from_raw(with_catalog) };
        let insert = |id, uuid: &[u8], channel: &[u8], stopping| {
            let entry = Box::new(Owner {
                stopping,
                retired: &retired,
                released: &released,
            });
            unsafe {
                beam_rtsp_sessions_insert(
                    &catalog,
                    id,
                    NonNull::from(Box::leak(entry)).cast(),
                    Text::view(uuid),
                    Text::view(channel),
                )
            }
        };
        assert_eq!(insert(1, b"host", b"", true), 1);
        assert_eq!(insert(2, b"host", b"pip", false), 2);
        assert_eq!(insert(2, b"duplicate", b"pip", false), 2);
        assert_eq!(insert(3, b"other", b"pip", false), 3);
        let count = |uuid, channel, by_channel| {
            let mut count = 0_usize;
            unsafe {
                beam_rtsp_sessions_visit(
                    &catalog,
                    &Query {
                        uuid: Text::view(uuid),
                        channel: Text::view(channel),
                        by_channel,
                    },
                    std::ptr::from_mut(&mut count).cast(),
                    count_matches,
                );
            }
            count
        };
        assert_eq!(count(b"host", b"", false), 2);
        assert_eq!(count(b"host", b"", true), 1);
        assert_eq!(count(b"host", b"pip", true), 1);
        assert_eq!(count(b"host", b"missing", true), 0);
        assert_eq!(count(b"duplicate", b"pip", true), 0);
        beam_rtsp_sessions_clear(&catalog, false);
        assert_eq!(beam_rtsp_sessions_count(&catalog), 2);
        assert_eq!(retired.get(), 1);
        assert_eq!(released.get(), 2);
        beam_rtsp_sessions_clear(&catalog, true);
        assert_eq!(beam_rtsp_sessions_count(&catalog), 0);
        assert_eq!(retired.get(), 3);
        assert_eq!(released.get(), 4);
    }

    #[test]
    fn retirement_does_not_block_lookups_and_keeps_resources_counted() {
        use std::{
            sync::mpsc::{self, Receiver, Sender},
            thread,
            time::Duration,
        };

        const TIMEOUT: Duration = Duration::from_secs(3);
        struct Shutdown {
            entered: Sender<()>,
            finish: Receiver<()>,
        }

        unsafe extern "C" fn release(owner: NonNull<c_void>) {
            drop(unsafe { Box::from_raw(owner.cast::<Shutdown>().as_ptr()) });
        }
        unsafe extern "C" fn stopping(_: NonNull<c_void>) -> bool {
            true
        }
        unsafe extern "C" fn retire(owner: NonNull<c_void>) {
            let gate = unsafe { owner.cast::<Shutdown>().as_ref() };
            if gate.entered.send(()).is_ok() {
                let _ = gate.finish.recv_timeout(TIMEOUT * 2);
            }
        }

        let catalog = unsafe {
            Box::from_raw(beam_rtsp_sessions_new(&Operations {
                release,
                stopping,
                retire,
            }))
        };
        let (entered, started) = mpsc::channel();
        let (finish, done) = mpsc::channel();
        let owner = NonNull::from(Box::leak(Box::new(Shutdown {
            entered,
            finish: done,
        })))
        .cast();
        unsafe {
            beam_rtsp_sessions_insert(&catalog, 1, owner, Text::view(b"host"), Text::view(b"pip"));
        }
        thread::scope(|scope| {
            scope.spawn(|| beam_rtsp_sessions_clear(&catalog, false));
            started.recv_timeout(TIMEOUT).expect("retirement started");
            let (result, metadata) = mpsc::channel();
            let catalog = &catalog;
            scope.spawn(move || {
                let count = beam_rtsp_sessions_count(catalog);
                let mut visible = 0_usize;
                unsafe {
                    beam_rtsp_sessions_visit(
                        catalog,
                        std::ptr::null(),
                        std::ptr::from_mut(&mut visible).cast(),
                        count_matches,
                    );
                }
                result.send((count, visible)).unwrap();
            });
            let during_join = metadata.recv_timeout(TIMEOUT);
            finish.send(()).expect("retirement unblocked");
            assert_eq!(during_join.expect("queries do not wait for join"), (1, 0));
        });
        assert_eq!(beam_rtsp_sessions_count(&catalog), 0);
    }
}
