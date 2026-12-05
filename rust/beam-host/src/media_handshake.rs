use std::{
    sync::{Arc, Condvar, Mutex},
    time::Duration,
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct MediaPeer {
    pub(crate) address: [u8; 16],
    pub(crate) scope_id: u32,
    pub(crate) port: u16,
    pub(crate) ipv6: u8,
}

#[derive(Default)]
enum Status {
    #[default]
    Waiting,
    Received(MediaPeer),
    Cancelled,
}

#[derive(Default)]
pub struct MediaHandshake {
    status: Mutex<Status>,
    changed: Condvar,
}

impl MediaHandshake {
    pub(crate) fn offer(&self, peer: MediaPeer) {
        let mut status = self.status.lock().expect("media handshake");
        if matches!(*status, Status::Waiting) {
            *status = Status::Received(peer);
            self.changed.notify_one();
        }
    }

    fn cancel(&self) {
        *self.status.lock().expect("media handshake") = Status::Cancelled;
        self.changed.notify_one();
    }

    pub(crate) fn wait(&self, timeout: Duration) -> Result<MediaPeer, WaitError> {
        let status = self.status.lock().expect("media handshake");
        let (status, _) = self
            .changed
            .wait_timeout_while(status, timeout, |status| matches!(status, Status::Waiting))
            .expect("media handshake");
        match *status {
            Status::Received(peer) => Ok(peer),
            Status::Waiting => Err(WaitError::TimedOut),
            Status::Cancelled => Err(WaitError::Cancelled),
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
#[repr(u8)]
pub(crate) enum WaitError {
    Cancelled = 1,
    TimedOut = 2,
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_media_handshake_create() -> *const MediaHandshake {
    Arc::into_raw(Arc::new(MediaHandshake::default()))
}

/// # Safety
/// The owning handle provided by `beam_media_handshake_create` is consumed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_media_handshake_free(handshake: *const MediaHandshake) {
    drop(unsafe { Arc::from_raw(handshake) });
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_media_handshake_cancel(handshake: &MediaHandshake) {
    handshake.cancel();
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_media_handshake_wait(
    handshake: &MediaHandshake,
    timeout_ms: u32,
    peer: &mut MediaPeer,
) -> u8 {
    match handshake.wait(Duration::from_millis(timeout_ms.into())) {
        Ok(received) => {
            *peer = received;
            0
        }
        Err(error) => error as u8,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{sync::Barrier, thread};

    const PEER: MediaPeer = MediaPeer {
        address: [1; 16],
        scope_id: 3,
        port: 49009,
        ipv6: 1,
    };

    #[test]
    fn saves_first_ping_received_before_worker_waits() {
        let handshake = MediaHandshake::default();
        assert_eq!(handshake.wait(Duration::ZERO), Err(WaitError::TimedOut));
        handshake.offer(PEER);
        handshake.offer(MediaPeer { port: 9, ..PEER });
        assert_eq!(handshake.wait(Duration::ZERO), Ok(PEER));
    }

    #[test]
    fn cancel_wakes_worker_and_discards_late_ping() {
        let handshake = MediaHandshake::default();
        let start = Barrier::new(2);
        thread::scope(|scope| {
            scope.spawn(|| {
                start.wait();
                assert_eq!(
                    handshake.wait(Duration::from_secs(3)),
                    Err(WaitError::Cancelled)
                );
            });
            start.wait();
            handshake.cancel();
            handshake.offer(PEER);
        });
        assert_eq!(handshake.wait(Duration::ZERO), Err(WaitError::Cancelled));
    }
}
