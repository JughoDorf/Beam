use std::{
    ffi::c_void,
    ptr,
    sync::{Arc, Condvar, Mutex},
    time::{Duration, Instant},
};

use windows::{
    Foundation::{TimeSpan, TypedEventHandler},
    Graphics::{
        Capture::{
            Direct3D11CaptureFrame, Direct3D11CaptureFramePool, GraphicsCaptureItem,
            GraphicsCaptureSession,
        },
        DirectX::{Direct3D11::IDirect3DDevice, DirectXPixelFormat},
        SizeInt32,
    },
    Win32::{
        Foundation::{
            E_INVALIDARG, E_NOINTERFACE, E_NOTIMPL, E_POINTER, RO_E_CLOSED, RPC_E_CHANGED_MODE,
        },
        Graphics::{
            Direct3D11::ID3D11Texture2D,
            Dxgi::{
                DXGI_ERROR_ACCESS_LOST, DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET,
                IDXGIDevice, IDXGIOutput,
            },
        },
        System::{
            Performance::QueryPerformanceFrequency,
            WinRT::{
                Direct3D11::{CreateDirect3D11DeviceFromDXGIDevice, IDirect3DDxgiInterfaceAccess},
                Graphics::Capture::IGraphicsCaptureItemInterop,
                RO_INIT_MULTITHREADED, RoInitialize, RoUninitialize,
            },
        },
    },
    core::{Error, HRESULT, IInspectable, IUnknown, Interface, Result, factory},
};

use crate::wgc_target::{OutputIdentity, Target};

const OK: HRESULT = HRESULT(0);
const TICKS_PER_SECOND: i128 = 10_000_000;

struct Apartment(bool);

impl Apartment {
    fn initialize() -> std::result::Result<Self, HRESULT> {
        match unsafe { RoInitialize(RO_INIT_MULTITHREADED) } {
            Ok(()) => Ok(Self(true)),
            Err(error) if error.code() == RPC_E_CHANGED_MODE => Ok(Self(false)),
            Err(error) => Err(error.code()),
        }
    }
}

impl Drop for Apartment {
    fn drop(&mut self) {
        if self.0 {
            unsafe { RoUninitialize() };
        }
    }
}

fn initialize_apartment() -> Result<()> {
    thread_local! {
        static APARTMENT: std::result::Result<Apartment, HRESULT> = Apartment::initialize();
    }
    APARTMENT.with(|state| {
        state
            .as_ref()
            .map(|_| ())
            .map_err(|code| Error::from_hresult(*code))
    })
}

struct Frame(Direct3D11CaptureFrame);

impl Drop for Frame {
    fn drop(&mut self) {
        let _ = self.0.Close();
    }
}

#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum FailureStage {
    TargetClosed = 1,
    FramePool,
    SizeChanged,
    ReadFrame,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FrameFailure {
    code: HRESULT,
    stage: FailureStage,
}
const _: () = assert!(std::mem::size_of::<FrameFailure>() == 8);

impl FrameFailure {
    const TARGET_CLOSED: Self = Self {
        code: RO_E_CLOSED,
        stage: FailureStage::TargetClosed,
    };
}

impl From<Error> for FrameFailure {
    fn from(error: Error) -> Self {
        Self {
            code: error.code(),
            stage: FailureStage::ReadFrame,
        }
    }
}

struct Mailbox<T> {
    state: Mutex<State<T>>,
    changed: Condvar,
}

struct State<T> {
    latest: Option<T>,
    failure: Option<FrameFailure>,
}

impl<T> Mailbox<T> {
    fn new() -> Self {
        Self {
            state: Mutex::new(State {
                latest: None,
                failure: None,
            }),
            changed: Condvar::new(),
        }
    }

    fn publish(&self, frame: T) {
        let mut state = self.state.lock().expect("WGC mailbox");
        if state.failure.is_some() {
            return;
        }
        let stale = state.latest.replace(frame);
        drop(state);
        // Closing a WinRT frame returns its buffer to the capture pool.
        drop(stale);
        self.changed.notify_one();
    }

    fn receive(&self, timeout: Duration) -> std::result::Result<Option<T>, FrameFailure> {
        let state = self.state.lock().expect("WGC mailbox");
        let (mut state, _) = self
            .changed
            .wait_timeout_while(state, timeout, |state| {
                state.failure.is_none() && state.latest.is_none()
            })
            .expect("WGC mailbox");
        if let Some(failure) = state.failure {
            Err(failure)
        } else {
            Ok(state.latest.take())
        }
    }

    fn close(&self, failure: FrameFailure) {
        let mut state = self.state.lock().expect("WGC mailbox");
        // Preserve the first terminal notification when the target and frame
        // pool report the same loss from different callback threads.
        state.failure.get_or_insert(failure);
        let stale = state.latest.take();
        drop(state);
        drop(stale);
        self.changed.notify_all();
    }
}

pub struct Capture {
    pool: Direct3D11CaptureFramePool,
    target: Arc<Target>,
    session: GraphicsCaptureSession,
    arrived: Option<i64>,
    closed: Option<i64>,
    frames: Arc<Mailbox<Frame>>,
    consumed: Option<Frame>,
    size: SizeInt32,
    frequency: i64,
    cursor_visible: Option<bool>,
}

impl Drop for Capture {
    fn drop(&mut self) {
        let _ = initialize_apartment();
        self.frames.close(FrameFailure::TARGET_CLOSED);
        if let Some(token) = self.arrived.take() {
            let _ = self.pool.RemoveFrameArrived(token);
        }
        if let Some(token) = self.closed.take() {
            let _ = self.target.item.RemoveClosed(token);
        }
        self.consumed.take();
        let _ = self.session.Close();
        let _ = self.pool.Close();
    }
}

#[repr(C)]
#[derive(Default)]
pub struct OpenResult {
    status: HRESULT,
    border: HRESULT,
    interval: HRESULT,
    device_us: u32,
    output_us: u32,
    factory_us: u32,
    monitor_us: u32,
    size_us: u32,
    resources_us: u32,
    callbacks_us: u32,
    border_us: u32,
    interval_us: u32,
    start_us: u32,
    total_us: u32,
    target_reused: u32,
    target_retry: u32,
}
const _: () = assert!(std::mem::size_of::<OpenResult>() == 64);

#[derive(Clone, Copy)]
struct CaptureSettings {
    format: DirectXPixelFormat,
    fps: i32,
    frequency: i64,
}

fn measure<T>(elapsed_us: &mut u32, operation: impl FnOnce() -> T) -> T {
    let start = Instant::now();
    let result = operation();
    *elapsed_us = start.elapsed().as_micros().min(u128::from(u32::MAX)) as u32;
    result
}

impl Capture {
    fn start(
        output: &IDXGIOutput,
        device: &IUnknown,
        format: i32,
        fps: i32,
        report: &mut OpenResult,
    ) -> Result<Self> {
        let (winrt_device, frequency) = measure(&mut report.device_us, || {
            initialize_apartment()?;
            if fps <= 0 {
                return Err(Error::from_hresult(E_INVALIDARG));
            }
            if !GraphicsCaptureSession::IsSupported()? {
                return Err(Error::from_hresult(E_NOTIMPL));
            }
            let mut frequency = 0;
            unsafe { QueryPerformanceFrequency(&mut frequency)? };
            if frequency <= 0 {
                return Err(Error::from_hresult(E_NOTIMPL));
            }
            let dxgi = device.cast::<IDXGIDevice>()?;
            let winrt_device = unsafe { CreateDirect3D11DeviceFromDXGIDevice(&dxgi)? }
                .cast::<IDirect3DDevice>()?;
            Ok((winrt_device, frequency))
        })?;
        let desc = measure(&mut report.output_us, || unsafe { output.GetDesc() })?;
        let identity = OutputIdentity::read(output, &desc);
        let settings = CaptureSettings {
            format: DirectXPixelFormat(format),
            fps,
            frequency,
        };
        if let Some(target) = identity.as_ref().and_then(OutputIdentity::cached) {
            if let Ok(capture) =
                Self::open_session(Arc::clone(&target), &winrt_device, settings, report)
            {
                report.target_reused = 1;
                return Ok(capture);
            }
            // A failed reuse always gives the normal target creation path a turn.
            target.invalidate();
            report.target_retry = 1;
        }
        let interop = measure(&mut report.factory_us, || {
            factory::<GraphicsCaptureItem, IGraphicsCaptureItemInterop>()
        })?;
        let item = measure(&mut report.monitor_us, || unsafe {
            interop.CreateForMonitor(desc.Monitor)
        })?;
        let target = Target::new(item);
        let capture = Self::open_session(Arc::clone(&target), &winrt_device, settings, report)?;
        if let Some(identity) = identity {
            identity.remember(output, &target);
        }
        Ok(capture)
    }

    fn open_session(
        target: Arc<Target>,
        winrt_device: &IDirect3DDevice,
        settings: CaptureSettings,
        report: &mut OpenResult,
    ) -> Result<Self> {
        let size = measure(&mut report.size_us, || target.item.Size())?;
        let (pool, session) = measure(&mut report.resources_us, || {
            let pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
                winrt_device,
                settings.format,
                2,
                size,
            )?;
            match pool.CreateCaptureSession(&target.item) {
                Ok(session) => Ok((pool, session)),
                Err(error) => {
                    let _ = pool.Close();
                    Err(error)
                }
            }
        })?;
        let mut capture = Self {
            pool,
            target,
            session,
            arrived: None,
            closed: None,
            frames: Arc::new(Mailbox::new()),
            consumed: None,
            size,
            frequency: settings.frequency,
            cursor_visible: None,
        };
        measure(&mut report.callbacks_us, || {
            let queue = Arc::clone(&capture.frames);
            let handler = TypedEventHandler::<Direct3D11CaptureFramePool, IInspectable>::new(
                move |sender, _| {
                    if let Some(pool) = sender.as_ref() {
                        let mut raw = ptr::null_mut();
                        // An empty pool may return S_OK and a null frame.
                        let code =
                            unsafe { (pool.vtable().TryGetNextFrame)(pool.as_raw(), &mut raw) };
                        if code.is_ok() && !raw.is_null() {
                            queue.publish(Frame(unsafe { Direct3D11CaptureFrame::from_raw(raw) }));
                        } else if reopen(code) {
                            queue.close(FrameFailure {
                                code,
                                stage: FailureStage::FramePool,
                            });
                        }
                    }
                    Ok(())
                },
            );
            capture.arrived = Some(capture.pool.FrameArrived(&handler)?);
            let queue = Arc::clone(&capture.frames);
            let handler =
                TypedEventHandler::<GraphicsCaptureItem, IInspectable>::new(move |_, _| {
                    queue.close(FrameFailure::TARGET_CLOSED);
                    Ok(())
                });
            capture.closed = Some(capture.target.item.Closed(&handler)?);
            Ok::<(), Error>(())
        })?;
        // These optional WinRT properties may not exist or the OS may reject them.
        report.border = measure(&mut report.border_us, || {
            status(capture.session.SetIsBorderRequired(false))
        });
        report.interval = measure(&mut report.interval_us, || {
            status(capture.session.SetMinUpdateInterval(TimeSpan {
                Duration: (TICKS_PER_SECOND / (i128::from(settings.fps) * 2)) as i64,
            }))
        });
        measure(&mut report.start_us, || capture.session.StartCapture())?;
        if !capture.target.active() {
            return Err(Error::from_hresult(RO_E_CLOSED));
        }
        Ok(capture)
    }

    fn next(
        &mut self,
        timeout: Duration,
    ) -> std::result::Result<Option<(ID3D11Texture2D, u64)>, FrameFailure> {
        self.consumed.take();
        let Some(frame) = self.frames.receive(timeout)? else {
            return Ok(None);
        };
        if frame.0.ContentSize()? != self.size {
            return Err(FrameFailure {
                code: DXGI_ERROR_ACCESS_LOST,
                stage: FailureStage::SizeChanged,
            });
        }
        let access = frame.0.Surface()?.cast::<IDirect3DDxgiInterfaceAccess>()?;
        let texture = unsafe { access.GetInterface::<ID3D11Texture2D>()? };
        let timestamp = as_qpc(frame.0.SystemRelativeTime()?.Duration, self.frequency);
        self.consumed = Some(frame);
        Ok(Some((texture, timestamp)))
    }
}

fn as_qpc(timestamp: i64, frequency: i64) -> u64 {
    (i128::from(timestamp.max(0)) * i128::from(frequency) / TICKS_PER_SECOND) as u64
}

fn status(result: Result<()>) -> HRESULT {
    result.map_or_else(|error| error.code(), |()| OK)
}

fn reopen(code: HRESULT) -> bool {
    matches!(
        code,
        RO_E_CLOSED | DXGI_ERROR_ACCESS_LOST | DXGI_ERROR_DEVICE_REMOVED | DXGI_ERROR_DEVICE_RESET
    )
}

/// # Safety
/// Output and device are live borrowed COM interfaces. The result is writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wgc_open(
    output: *mut c_void,
    device: *mut c_void,
    format: i32,
    fps: i32,
    report: &mut OpenResult,
) -> *mut Capture {
    *report = OpenResult {
        status: E_POINTER,
        ..OpenResult::default()
    };
    let (Some(output), Some(device)) =
        (unsafe { IDXGIOutput::from_raw_borrowed(&output) }, unsafe {
            IUnknown::from_raw_borrowed(&device)
        })
    else {
        return ptr::null_mut();
    };
    let start = Instant::now();
    let capture = Capture::start(output, device, format, fps, report);
    report.total_us = start.elapsed().as_micros().min(u128::from(u32::MAX)) as u32;
    match capture {
        Ok(capture) => {
            report.status = OK;
            Box::into_raw(Box::new(capture))
        }
        Err(error) => {
            report.status = error.code();
            ptr::null_mut()
        }
    }
}

/// # Safety
/// All outputs are writable. On success the texture is owned by the caller;
/// the frame remains in the capture until release. Native calls are serialized.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wgc_next(
    capture: &mut Capture,
    milliseconds: u32,
    texture: *mut *mut c_void,
    timestamp: &mut u64,
    failure: *mut FrameFailure,
) -> i32 {
    match capture.next(Duration::from_millis(milliseconds.into())) {
        Ok(Some((frame, qpc))) => {
            unsafe { texture.write(frame.into_raw()) };
            *timestamp = qpc;
            0
        }
        Ok(None) => 2,
        Err(problem) => {
            unsafe { failure.write(problem) };
            if reopen(problem.code) {
                capture.target.invalidate();
                1
            } else {
                4
            }
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_wgc_release(capture: &mut Capture) {
    capture.consumed.take();
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_wgc_cursor(capture: &mut Capture, visible: bool) -> HRESULT {
    if capture.cursor_visible == Some(visible) {
        return OK;
    }
    let result = status(capture.session.SetIsCursorCaptureEnabled(visible));
    if result == OK || result == E_NOINTERFACE {
        capture.cursor_visible = Some(visible);
    }
    result
}

/// # Safety
/// The capture came from beam_wgc_open. Native consumers must have stopped.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wgc_close(capture: *mut Capture) {
    drop(unsafe { Box::from_raw(capture) });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wgc_only_delivers_the_newest_pending_frame() {
        let frames = Mailbox::new();
        frames.publish(1);
        frames.publish(2);
        assert_eq!(frames.receive(Duration::ZERO), Ok(Some(2)));
        assert_eq!(frames.receive(Duration::ZERO), Ok(None));
        let device = FrameFailure {
            code: DXGI_ERROR_DEVICE_REMOVED,
            stage: FailureStage::FramePool,
        };
        frames.close(device);
        frames.close(FrameFailure::TARGET_CLOSED);
        frames.publish(3);
        assert_eq!(frames.receive(Duration::ZERO), Err(device));
    }

    #[test]
    fn wgc_converts_100ns_timestamps_to_qpc_frequency() {
        assert_eq!(as_qpc(20_000_000, 3_000_000), 6_000_000);
        assert_eq!(as_qpc(-1, 3_000_000), 0);
    }
}
