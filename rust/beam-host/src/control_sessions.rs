use std::{
    collections::HashMap,
    ffi::c_void,
    sync::Mutex,
    time::{Duration, Instant},
};

use crate::server_info::Text;

type Handle = usize;
type Init = unsafe extern "C" fn(Handle);
type Claim = unsafe extern "C" fn(Handle, Handle) -> bool;
type SessionCallback = unsafe extern "C" fn(*mut c_void, Handle);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
#[allow(dead_code)] // The native phase callback supplies the first three variants.
enum Phase {
    Open,
    Stopping,
    Graceful,
    Shutdown,
}

#[repr(C)]
struct Callbacks {
    stopping: unsafe extern "C" fn(*mut c_void) -> bool,
    app_running: unsafe extern "C" fn(*mut c_void) -> bool,
    pump: unsafe extern "C" fn(*mut c_void),
    timed_out: SessionCallback,
    phase: unsafe extern "C" fn(Handle) -> Phase,
    pending: SessionCallback,
    finish: unsafe extern "C" fn(*mut c_void, Handle, Phase),
}

enum Identity {
    Token(u32),
    Address(String),
}

impl Identity {
    fn matches(&self, token: u32, address: &str) -> bool {
        match self {
            Self::Token(expected) => token == *expected,
            Self::Address(expected) => address == expected,
        }
    }
}

struct Session {
    handle: Handle,
    identity: Identity,
    peer: Option<Handle>,
    activity: Instant,
    timeout: Duration,
}

struct State {
    accepting: bool,
    // Preserve registration order for older peers matched by address.
    sessions: Vec<Session>,
    peers: HashMap<Handle, usize>,
}

impl State {
    fn new() -> Self {
        Self {
            accepting: true,
            sessions: Vec::new(),
            peers: HashMap::new(),
        }
    }

    fn touch(&mut self, peer: Handle, now: Instant) -> Option<Handle> {
        let session = &mut self.sessions[*self.peers.get(&peer)?];
        session.activity = now;
        Some(session.handle)
    }

    fn claim(
        &mut self,
        peer: Handle,
        token: u32,
        address: &str,
        now: Instant,
        attach: impl Fn(Handle, Handle) -> bool,
    ) -> Option<Handle> {
        if let Some(handle) = self.touch(peer, now) {
            return Some(handle);
        }
        let (index, session) = self.sessions.iter_mut().enumerate().find(|(_, session)| {
            session.peer.is_none()
                && session.identity.matches(token, address)
                && attach(session.handle, peer)
        })?;
        session.peer = Some(peer);
        session.activity = now;
        self.peers.insert(peer, index);
        Some(session.handle)
    }

    fn remove(&mut self, index: usize) -> Session {
        let removed = self.sessions.remove(index);
        if let Some(peer) = removed.peer {
            self.peers.remove(&peer);
        }
        for (offset, session) in self.sessions[index..].iter().enumerate() {
            if let Some(peer) = session.peer {
                *self.peers.get_mut(&peer).expect("attached control peer") = index + offset;
            }
        }
        removed
    }

    /// Native sessions remain alive until the finish callback signals their joiner.
    unsafe fn sweep(&mut self, now: Instant, context: *mut c_void, callbacks: &Callbacks) -> bool {
        let mut awaiting_peer = false;
        let mut index = 0;
        while index < self.sessions.len() && !unsafe { (callbacks.stopping)(context) } {
            let session = &self.sessions[index];
            if now.saturating_duration_since(session.activity) > session.timeout {
                unsafe { (callbacks.timed_out)(context, session.handle) };
            }
            match unsafe { (callbacks.phase)(session.handle) } {
                Phase::Open => {
                    if session.peer.is_some() {
                        unsafe { (callbacks.pending)(context, session.handle) };
                    } else {
                        awaiting_peer = true;
                    }
                    index += 1;
                }
                phase => {
                    let removed = self.remove(index);
                    unsafe { (callbacks.finish)(context, removed.handle, phase) };
                }
            }
        }
        awaiting_peer
    }
}

struct ControlHub(Mutex<State>);

#[unsafe(no_mangle)]
extern "C" fn beam_control_hub_create() -> *mut ControlHub {
    Box::into_raw(Box::new(ControlHub(Mutex::new(State::new()))))
}

/// The caller has joined the sole control worker and releases its hub once.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_hub_free(hub: *mut ControlHub) {
    drop(unsafe { Box::from_raw(hub) });
}

/// The native session has started its media workers but holds them in STARTING.
/// init publishes its initial state and UDP routes while registration is locked.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_hub_register(
    hub: &ControlHub,
    handle: Handle,
    use_token: bool,
    token: u32,
    address: Text,
    timeout_ms: u64,
    init: Init,
) -> bool {
    let identity = if use_token {
        Identity::Token(token)
    } else {
        let Ok(address) = (unsafe { address.read() }) else {
            return false;
        };
        Identity::Address(address.to_owned())
    };
    let mut state = hub.0.lock().expect("control session registry");
    if !state.accepting {
        return false;
    }
    state.sessions.push(Session {
        handle,
        identity,
        peer: None,
        activity: Instant::now(),
        timeout: Duration::from_millis(timeout_ms),
    });
    unsafe { init(handle) };
    true
}

/// Used on the control worker for a packet or disconnect from an existing peer.
#[unsafe(no_mangle)]
extern "C" fn beam_control_hub_touch(hub: &ControlHub, peer: Handle) -> Handle {
    hub.0
        .lock()
        .expect("control session registry")
        .touch(peer, Instant::now())
        .unwrap_or_default()
}

/// attach claims an eligible native session synchronously, with the hub locked.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_hub_claim(
    hub: &ControlHub,
    peer: Handle,
    token: u32,
    address: Text,
    attach: Claim,
) -> Handle {
    let Ok(address) = (unsafe { address.read() }) else {
        return 0;
    };
    hub.0
        .lock()
        .expect("control session registry")
        .claim(
            peer,
            token,
            address,
            Instant::now(),
            |handle, peer| unsafe { attach(handle, peer) },
        )
        .unwrap_or_default()
}

/// Only one control worker calls this. Native callbacks are synchronous and do
/// not reenter the hub except through pump, which runs outside the registry lock.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_hub_run(
    hub: &ControlHub,
    context: *mut c_void,
    callbacks: &Callbacks,
) {
    while !unsafe { (callbacks.stopping)(context) } {
        let awaiting_peer = unsafe {
            hub.0.lock().expect("control session registry").sweep(
                Instant::now(),
                context,
                callbacks,
            )
        };
        if !awaiting_peer && !unsafe { (callbacks.app_running)(context) } {
            break;
        }
        unsafe { (callbacks.pump)(context) };
    }

    let mut state = hub.0.lock().expect("control session registry");
    state.accepting = false;
    state.peers.clear();
    for session in state.sessions.drain(..) {
        unsafe { (callbacks.finish)(context, session.handle, Phase::Shutdown) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn entry(handle: Handle, identity: Identity) -> Session {
        Session {
            handle,
            identity,
            peer: None,
            activity: Instant::now(),
            timeout: Duration::from_secs(1),
        }
    }

    #[test]
    fn claims_tokens_and_legacy_addresses_without_crossing_sessions() {
        let mut state = State::new();
        state.sessions = vec![
            entry(50, Identity::Token(100)),
            entry(51, Identity::Address("127.0.0.1".into())),
            entry(52, Identity::Address("127.0.0.1".into())),
        ];
        let now = Instant::now();
        assert_eq!(state.claim(2, 101, "::1", now, |_, _| true), None);
        assert_eq!(state.claim(2, 101, "127.0.0.1", now, |_, _| true), Some(51));
        assert_eq!(state.claim(3, 100, "::1", now, |_, _| true), Some(50));
        assert_eq!(state.claim(4, 100, "::1", now, |_, _| true), None);
        assert_eq!(state.claim(5, 0, "127.0.0.1", now, |_, _| false), None);
        assert_eq!(state.claim(5, 0, "127.0.0.1", now, |_, _| true), Some(52));
        assert_eq!(state.remove(0).handle, 50);
        assert_eq!(state.touch(3, now), None);
        assert_eq!(state.touch(2, now), Some(51));
        assert_eq!(state.touch(5, now), Some(52));
    }

    #[test]
    fn expires_inactive_peers_and_keeps_pending_sessions_until_shutdown() {
        struct Trace {
            ended: Vec<(Handle, Phase)>,
            timeouts: Vec<Handle>,
            pending: Vec<Handle>,
        }
        unsafe extern "C" fn stopping(_: *mut c_void) -> bool {
            false
        }
        unsafe extern "C" fn app_running(_: *mut c_void) -> bool {
            false
        }
        unsafe extern "C" fn pump(_: *mut c_void) {
            unreachable!()
        }
        unsafe extern "C" fn timeout(trace: *mut c_void, handle: Handle) {
            unsafe { &mut *trace.cast::<Trace>() }.timeouts.push(handle);
        }
        unsafe extern "C" fn phase(handle: Handle) -> Phase {
            match handle {
                1 => Phase::Stopping,
                3 => Phase::Graceful,
                _ => Phase::Open,
            }
        }
        unsafe extern "C" fn pending(trace: *mut c_void, handle: Handle) {
            unsafe { &mut *trace.cast::<Trace>() }.pending.push(handle);
        }
        unsafe extern "C" fn finish(trace: *mut c_void, handle: Handle, phase: Phase) {
            unsafe { &mut *trace.cast::<Trace>() }
                .ended
                .push((handle, phase));
        }
        let mut trace = Trace {
            ended: Vec::new(),
            timeouts: Vec::new(),
            pending: Vec::new(),
        };
        let context = (&mut trace as *mut Trace).cast();
        let callbacks = Callbacks {
            stopping,
            app_running,
            pump,
            timed_out: timeout,
            phase,
            pending,
            finish,
        };
        let mut state = State::new();
        state.sessions = (1..=4)
            .map(|i| entry(i, Identity::Token(i as u32)))
            .collect();
        let later = Instant::now() + Duration::from_secs(2);
        state.claim(50, 1, "", later - Duration::from_secs(2), |_, _| true);
        state.claim(60, 2, "", later, |_, _| true);
        state.claim(70, 3, "", later, |_, _| true);
        state.sessions[3].activity = later;
        assert!(unsafe { state.sweep(later, context, &callbacks) });
        assert_eq!(trace.timeouts, [1]);
        assert_eq!(trace.ended, [(1, Phase::Stopping), (3, Phase::Graceful)]);
        assert_eq!(trace.pending, [2]);
        assert_eq!(state.touch(50, later), None);
        assert_eq!(state.touch(70, later), None);
        assert_eq!(state.touch(60, later), Some(2));

        // When the final peer attaches, the stopped app lets the worker drain the hub.
        state.claim(80, 4, "", later, |_, _| true);
        let hub = ControlHub(Mutex::new(state));
        unsafe { beam_control_hub_run(&hub, context, &callbacks) };
        let state = hub.0.lock().unwrap();
        assert!(!state.accepting && state.sessions.is_empty() && state.peers.is_empty());
        assert_eq!(
            trace.ended[2..],
            [(2, Phase::Shutdown), (4, Phase::Shutdown)]
        );
    }
}
