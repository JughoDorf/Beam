use super::rtsp::{MAX_REQUEST, Reply, Request, parse_request};
use socket2::{Domain, Protocol, Socket, Type};
use std::{
    ffi::c_void,
    future::pending,
    io,
    net::{Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener as StdListener},
    ptr,
    sync::{
        Mutex,
        atomic::{AtomicBool, Ordering},
    },
    time::Duration,
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{TcpListener, TcpStream},
    runtime::Builder,
    sync::{Notify, watch},
    task::{JoinSet, LocalSet},
    time::{Instant, sleep_until, timeout},
};
use zeroize::Zeroize;

const SOCKET_LIMIT: usize = 128;
const IO_TIMEOUT: Duration = Duration::from_secs(15);

#[repr(C)]
struct Address {
    bytes: [u8; 16],
    scope: u32,
    ipv6: bool,
}

impl From<SocketAddr> for Address {
    fn from(address: SocketAddr) -> Self {
        match address {
            SocketAddr::V4(address) => {
                let mut bytes = [0; 16];
                bytes[..4].copy_from_slice(&address.ip().octets());
                Self {
                    bytes,
                    scope: 0,
                    ipv6: false,
                }
            }
            SocketAddr::V6(address) => Self {
                bytes: address.ip().octets(),
                scope: address.scope_id(),
                ipv6: true,
            },
        }
    }
}

#[repr(C)]
struct Lease {
    owner: *mut c_void,
    key: [u8; 16],
    encrypted: bool,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Callbacks {
    acquire: unsafe extern "C" fn(*mut c_void, *mut Lease) -> bool,
    release: unsafe extern "C" fn(*mut c_void),
    dispatch: unsafe extern "C" fn(
        *mut c_void,
        *mut c_void,
        &Address,
        &Address,
        *const u8,
        *const Request,
        &mut Reply,
    ),
    maintenance: unsafe extern "C" fn(*mut c_void) -> u32,
    cleanup: unsafe extern "C" fn(*mut c_void),
}

#[derive(Clone, Copy)]
struct Native {
    context: *mut c_void,
    callbacks: Callbacks,
}

#[derive(Clone, Copy)]
struct Maintenance {
    context: *mut c_void,
    callback: unsafe extern "C" fn(*mut c_void) -> u32,
}

// The native host permits maintenance on a worker concurrently with metadata
// requests. The server drains the worker before the borrowed context expires.
unsafe impl Send for Maintenance {}

impl Maintenance {
    fn run(self) -> u32 {
        unsafe { (self.callback)(self.context) }
    }
}

struct Session {
    lease: Lease,
    release: unsafe extern "C" fn(*mut c_void),
}

impl Drop for Session {
    fn drop(&mut self) {
        self.lease.key.zeroize();
        unsafe { (self.release)(self.lease.owner) };
    }
}

impl Native {
    fn acquire(self) -> Option<Session> {
        let mut lease = Lease {
            owner: ptr::null_mut(),
            key: [0; 16],
            encrypted: false,
        };
        if !unsafe { (self.callbacks.acquire)(self.context, &mut lease) } || lease.owner.is_null() {
            return None;
        }
        Some(Session {
            lease,
            release: self.callbacks.release,
        })
    }

    fn maintenance(self) -> Maintenance {
        Maintenance {
            context: self.context,
            callback: self.callbacks.maintenance,
        }
    }
}

async fn serve(
    mut stream: TcpStream,
    peer: SocketAddr,
    session: Session,
    native: Native,
    mut retiring: watch::Receiver<bool>,
) {
    let Ok(local) = stream.local_addr() else {
        return;
    };
    let mut request_bytes = [0; MAX_REQUEST];
    let mut received = 0;
    let key = session.lease.encrypted.then_some(&session.lease.key);
    let framed = timeout(IO_TIMEOUT, async {
        loop {
            let bytes = stream.read(&mut request_bytes[received..]).await?;
            if bytes == 0 {
                return Ok::<_, io::Error>(None);
            }
            received += bytes;
            match parse_request(&mut request_bytes[..received], key) {
                Ok(None) if received < MAX_REQUEST => {}
                Ok(Some(request)) => return Ok(Some(Ok(request))),
                Ok(None) | Err(()) => return Ok(Some(Err(()))),
            }
        }
    })
    .await;
    let Ok(Ok(Some(request))) = framed else {
        return;
    };
    if request
        .as_ref()
        .is_ok_and(|request| request.is_announce(&request_bytes))
    {
        // ANNOUNCE starts the native stream and must wait for any display or
        // audio teardown. There is no yield between this check and dispatch.
        if retiring.wait_for(|active| !*active).await.is_err() {
            return;
        }
    }
    let mut reply = Reply::new();
    let request = request.as_ref().map_or(ptr::null(), ptr::from_ref);
    unsafe {
        (native.callbacks.dispatch)(
            native.context,
            session.lease.owner,
            &peer.into(),
            &local.into(),
            request_bytes.as_ptr(),
            request,
            &mut reply,
        );
    }
    drop(session);
    let _ = timeout(IO_TIMEOUT, async {
        stream.write_all(reply.bytes()).await?;
        stream.shutdown().await
    })
    .await;
}

#[derive(Default)]
struct Server {
    listener: Mutex<Option<StdListener>>,
    wake: Notify,
    stopped: AtomicBool,
}

impl Server {
    fn bind(&self, address: SocketAddr) -> io::Result<SocketAddr> {
        let socket = Socket::new(
            Domain::for_address(address),
            Type::STREAM,
            Some(Protocol::TCP),
        )?;
        socket.set_reuse_address(true)?;
        if address.is_ipv6() {
            socket.set_only_v6(false)?;
        }
        socket.set_nonblocking(true)?;
        socket.bind(&address.into())?;
        socket.listen(4096)?;
        let listener = StdListener::from(socket);
        let bound = listener.local_addr()?;
        *self.listener.lock().unwrap() = Some(listener);
        Ok(bound)
    }

    fn run(&self, native: Native) -> io::Result<()> {
        let listener = self.listener.lock().unwrap().take().ok_or_else(|| {
            io::Error::new(io::ErrorKind::NotConnected, "RTSP listener is not bound")
        })?;
        let runtime = Builder::new_current_thread()
            .enable_io()
            .enable_time()
            .build()?;
        let local = LocalSet::new();
        local.block_on(&runtime, self.accept(listener, native))
    }

    async fn accept(&self, listener: StdListener, native: Native) -> io::Result<()> {
        let listener = TcpListener::from_std(listener)?;
        let mut requests = JoinSet::new();
        let mut maintenance = JoinSet::new();
        let result = self
            .accept_until_stop(&listener, native, &mut requests, &mut maintenance)
            .await;
        drop(listener);
        requests.shutdown().await;
        // A blocking job cannot be aborted safely. Join it before the caller
        // runs final cleanup and releases the native context.
        let retired = maintenance
            .join_next()
            .await
            .transpose()
            .map_err(io::Error::other);
        result.and(retired.map(|_| ()))
    }

    async fn accept_until_stop(
        &self,
        listener: &TcpListener,
        native: Native,
        requests: &mut JoinSet<()>,
        maintenance: &mut JoinSet<u32>,
    ) -> io::Result<()> {
        let (retiring, retirement) = watch::channel(false);
        let mut maintenance_due = Some(Instant::now());
        while !self.stopped.load(Ordering::Acquire) {
            if maintenance.is_empty()
                && maintenance_due.is_some_and(|deadline| deadline <= Instant::now())
            {
                retiring.send_replace(true);
                maintenance_due = None;
                let operation = native.maintenance();
                maintenance.spawn_blocking(move || operation.run());
            }
            let next_deadline = maintenance_due.filter(|_| maintenance.is_empty());
            let next_maintenance = async {
                if let Some(deadline) = next_deadline {
                    sleep_until(deadline).await;
                } else {
                    pending::<()>().await;
                }
            };
            tokio::select! {
                _ = self.wake.notified() => maintenance_due = Some(Instant::now()),
                _ = next_maintenance => {}
                complete = maintenance.join_next(), if !maintenance.is_empty() => {
                    retiring.send_replace(false);
                    let wait_ms = complete.expect("one RTSP maintenance job").map_err(io::Error::other)?;
                    if maintenance_due.is_none() && wait_ms != u32::MAX {
                        maintenance_due = Some(Instant::now() + Duration::from_millis(u64::from(wait_ms)));
                    }
                }
                complete = requests.join_next(), if !requests.is_empty() => {
                    if let Some(Err(error)) = complete {
                        return Err(io::Error::other(error));
                    }
                }
                accepted = listener.accept() => {
                    let (stream, peer) = match accepted {
                        Ok(accepted) => accepted,
                        Err(error) if matches!(error.kind(),
                            io::ErrorKind::ConnectionAborted | io::ErrorKind::ConnectionReset |
                            io::ErrorKind::Interrupted) => continue,
                        Err(error) => return Err(error),
                    };
                    if requests.len() < SOCKET_LIMIT && let Some(session) = native.acquire() {
                        requests.spawn_local(serve(stream, peer, session, native, retirement.clone()));
                    }
                }
            }
        }
        Ok(())
    }
}

fn error_code(error: io::Error) -> i32 {
    error.raw_os_error().unwrap_or(-1)
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_server_new() -> *mut Server {
    Box::into_raw(Box::new(Server::default()))
}

/// There are no remaining callers of this handle.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_rtsp_server_free(server: *mut Server) {
    drop(unsafe { Box::from_raw(server) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_server_bind(server: &Server, ipv4_only: bool, port: u16) -> i32 {
    let address = if ipv4_only {
        SocketAddr::from((Ipv4Addr::UNSPECIFIED, port))
    } else {
        SocketAddr::from((Ipv6Addr::UNSPECIFIED, port))
    };
    server.bind(address).map_or_else(error_code, |_| 0)
}

/// The context and callbacks remain valid until this call returns.
/// Maintenance runs on a blocking worker and must be safe with concurrent
/// OPTIONS, DESCRIBE, SETUP and PLAY dispatch. It never overlaps ANNOUNCE,
/// another maintenance job, or the final cleanup callback.
#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_server_run(
    server: &Server,
    context: *mut c_void,
    callbacks: &Callbacks,
) -> i32 {
    let result = server.run(Native {
        context,
        callbacks: *callbacks,
    });
    // Close request sockets and drop every launch lease before touching media
    // sessions; no request can publish a new session after this point.
    unsafe { (callbacks.cleanup)(context) };
    result.map_or_else(error_code, |_| 0)
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_server_wake(server: &Server) {
    server.wake.notify_one();
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_server_stop(server: &Server) {
    server.stopped.store(true, Ordering::Release);
    server.wake.notify_one();
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::rtsp::beam_rtsp_reply_write;
    use std::{
        io::{Read, Write},
        net::TcpStream as BlockingStream,
        sync::{
            atomic::{AtomicU32, AtomicUsize},
            mpsc,
        },
        thread,
        time::Instant,
    };

    #[derive(Default)]
    struct TestState {
        accepted: AtomicUsize,
        released: AtomicUsize,
        released_at_cleanup: AtomicUsize,
        maintenance_calls: AtomicUsize,
        maintenance_wait_ms: AtomicU32,
        maintenance_gate: Mutex<Option<mpsc::Receiver<()>>>,
    }

    unsafe extern "C" fn acquire(context: *mut c_void, output: *mut Lease) -> bool {
        unsafe {
            (*context.cast::<TestState>())
                .accepted
                .fetch_add(1, Ordering::Release);
            (*output).owner = context;
        }
        true
    }

    unsafe extern "C" fn release(owner: *mut c_void) {
        unsafe {
            (*owner.cast::<TestState>())
                .released
                .fetch_add(1, Ordering::Release)
        };
    }

    unsafe extern "C" fn dispatch(
        _: *mut c_void,
        _: *mut c_void,
        _: &Address,
        _: &Address,
        _: *const u8,
        request: *const Request,
        output: &mut Reply,
    ) {
        if !request.is_null() {
            unsafe {
                beam_rtsp_reply_write(
                    output,
                    200,
                    c"OK".as_ptr(),
                    1,
                    ptr::null(),
                    0,
                    ptr::null(),
                    0,
                    ptr::null(),
                    &mut 0u32,
                );
            }
        }
    }

    unsafe extern "C" fn maintenance(context: *mut c_void) -> u32 {
        let state = unsafe { &*context.cast::<TestState>() };
        let wait = state.maintenance_wait_ms.swap(u32::MAX, Ordering::AcqRel);
        let gate = state.maintenance_gate.lock().unwrap().take();
        state.maintenance_calls.fetch_add(1, Ordering::Release);
        if let Some(gate) = gate {
            let _ = gate.recv_timeout(Duration::from_secs(5));
        }
        wait
    }

    unsafe extern "C" fn cleanup(context: *mut c_void) {
        let state = unsafe { &*context.cast::<TestState>() };
        state
            .released_at_cleanup
            .store(state.released.load(Ordering::Acquire), Ordering::Release);
    }

    struct Stop<'a>(&'a Server);

    impl Drop for Stop<'_> {
        fn drop(&mut self) {
            beam_rtsp_server_stop(self.0)
        }
    }

    fn connect(address: SocketAddr, timeout: Duration) -> BlockingStream {
        let stream = BlockingStream::connect_timeout(&address, timeout).unwrap();
        stream.set_read_timeout(Some(timeout)).unwrap();
        stream.set_write_timeout(Some(timeout)).unwrap();
        stream
    }

    #[test]
    fn stop_before_bind_is_not_lost_during_startup() {
        let server = Server::default();
        beam_rtsp_server_stop(&server);
        server.bind((Ipv4Addr::LOCALHOST, 0).into()).unwrap();
        assert!(server.stopped.load(Ordering::Acquire));
    }

    #[test]
    fn reads_a_split_request_and_releases_idle_connections_on_stop() {
        let server = Server::default();
        let bind = server.bind((Ipv4Addr::LOCALHOST, 0).into()).unwrap();
        let state = TestState::default();
        state.maintenance_wait_ms.store(u32::MAX, Ordering::Relaxed);
        thread::scope(|scope| {
            let worker = scope.spawn(|| {
                beam_rtsp_server_run(
                    &server,
                    ptr::from_ref(&state).cast_mut().cast(),
                    &Callbacks {
                        acquire,
                        release,
                        dispatch,
                        maintenance,
                        cleanup,
                    },
                )
            });
            let stop = Stop(&server);
            let limit = Duration::from_secs(2);
            let mut stream = connect(bind, limit);
            stream.write_all(b"OPTIONS / RTSP/1.0\r\nCSeq: ").unwrap();
            stream.write_all(b"1\r\n\r\n").unwrap();
            let mut response = Vec::new();
            stream.read_to_end(&mut response).unwrap();
            assert_eq!(response, b"RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n");
            let mut idle = connect(bind, limit);
            idle.write_all(b"OPTIONS").unwrap();
            let deadline = Instant::now() + limit;
            while state.accepted.load(Ordering::Acquire) < 2
                || state.maintenance_calls.load(Ordering::Acquire) == 0
            {
                assert!(
                    Instant::now() < deadline,
                    "the second connection or the initial maintenance pass did not start"
                );
                thread::yield_now();
            }
            assert_eq!(state.maintenance_calls.load(Ordering::Acquire), 1);
            state.maintenance_wait_ms.store(20, Ordering::Release);
            beam_rtsp_server_wake(&server);
            let deadline = Instant::now() + limit;
            while state.maintenance_calls.load(Ordering::Acquire) < 3 {
                assert!(
                    Instant::now() < deadline,
                    "maintenance wake or timer was lost"
                );
                thread::yield_now();
            }
            drop(stop);
            assert_eq!(worker.join().unwrap(), 0);
            assert_eq!(state.released.load(Ordering::Acquire), 2);
            assert_eq!(state.released_at_cleanup.load(Ordering::Acquire), 2);
        });
    }

    #[test]
    fn handshake_reads_continue_during_teardown_and_announce_waits() {
        let server = Server::default();
        let address = server.bind((Ipv4Addr::LOCALHOST, 0).into()).unwrap();
        let state = TestState::default();
        state.maintenance_wait_ms.store(u32::MAX, Ordering::Relaxed);
        let (finish, gate) = mpsc::channel();
        *state.maintenance_gate.lock().unwrap() = Some(gate);
        thread::scope(|scope| {
            let listener = scope.spawn(|| {
                beam_rtsp_server_run(
                    &server,
                    ptr::from_ref(&state).cast_mut().cast(),
                    &Callbacks {
                        acquire,
                        release,
                        dispatch,
                        maintenance,
                        cleanup,
                    },
                )
            });
            let stop = Stop(&server);
            let limit = Duration::from_secs(2);
            let wait_for_pass = |expected| {
                let deadline = Instant::now() + limit;
                while state.maintenance_calls.load(Ordering::Acquire) < expected {
                    assert!(Instant::now() < deadline, "maintenance did not start");
                    thread::yield_now();
                }
            };
            wait_for_pass(1);

            let mut announce = connect(address, Duration::from_millis(100));
            announce
                .write_all(b"ANNOUNCE / RTSP/1.0\r\nCSeq: 1\r\n\r\n")
                .unwrap();
            let mut options = connect(address, limit);
            options
                .write_all(b"OPTIONS / RTSP/1.0\r\nCSeq: 1\r\n\r\n")
                .unwrap();
            let mut reply = Vec::new();
            options
                .read_to_end(&mut reply)
                .expect("OPTIONS while maintenance is blocked");
            assert!(reply.starts_with(b"RTSP/1.0 200 OK"));
            let error = announce
                .read(&mut [0])
                .expect_err("ANNOUNCE waits for teardown");
            assert!(matches!(
                error.kind(),
                io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock
            ));
            finish.send(()).expect("worker still blocked");
            announce.set_read_timeout(Some(limit)).unwrap();
            reply.clear();
            announce.read_to_end(&mut reply).unwrap();
            assert!(reply.starts_with(b"RTSP/1.0 200 OK"));

            let (finish, gate) = mpsc::channel();
            *state.maintenance_gate.lock().unwrap() = Some(gate);
            beam_rtsp_server_wake(&server);
            wait_for_pass(2);
            let mut pending = connect(address, limit);
            pending
                .write_all(b"ANNOUNCE / RTSP/1.0\r\nCSeq: 1\r\n\r\n")
                .unwrap();
            let deadline = Instant::now() + limit;
            while state.accepted.load(Ordering::Acquire) < 3 {
                assert!(
                    Instant::now() < deadline,
                    "pending ANNOUNCE was never accepted"
                );
                thread::yield_now();
            }
            drop(stop);
            match pending.read(&mut [0]) {
                Ok(0) => {}
                Err(error)
                    if matches!(
                        error.kind(),
                        io::ErrorKind::ConnectionReset | io::ErrorKind::ConnectionAborted
                    ) => {}
                result => panic!("pending RTSP socket did not close: {result:?}"),
            }
            assert!(
                !listener.is_finished(),
                "native context still belongs to worker"
            );
            finish
                .send(())
                .expect("worker still blocked after sockets closed");
            assert_eq!(listener.join().unwrap(), 0);
            assert_eq!(state.released_at_cleanup.load(Ordering::Acquire), 3);
        });
    }
}
