use std::{
    ffi::c_void,
    io::{self, Write},
    ptr,
    sync::atomic::{AtomicBool, Ordering},
    thread,
    time::Duration,
};

use crate::{Decoder, Frame, Metrics, StreamRequest, transport};

pub const PREVIEW_WIDTH: i32 = 480;
pub const PREVIEW_HEIGHT: i32 = 270;
pub const PREVIEW_BYTES: usize = (PREVIEW_WIDTH as usize * PREVIEW_HEIGHT as usize * 3) / 2;

unsafe extern "C" {
    fn beam_copy_preview(frame: *const c_void, out: *mut u8, width: i32, height: i32) -> bool;
    fn beam_window_preview(window: *mut c_void, frame: *const u8, width: i32, height: i32) -> bool;
    fn beam_window_preview_rect(window: *mut c_void, x: f32, y: f32, w: f32, h: f32, opacity: u8);
}

pub fn run_preview(
    mut decoder: Decoder,
    request: StreamRequest<'_>,
    parent_gone: &AtomicBool,
) -> io::Result<()> {
    let finished = AtomicBool::new(false);
    thread::scope(|scope| {
        let monitor = thread::Builder::new()
            .name("BeamPiP parent".into())
            .spawn_scoped(scope, || {
                while !finished.load(Ordering::Acquire) {
                    if parent_gone.load(Ordering::Acquire) {
                        transport::cancel();
                        return;
                    }
                    thread::park_timeout(Duration::from_millis(150));
                }
            })?;
        let mut frame = vec![0; PREVIEW_BYTES];
        let mut stdout = io::stdout().lock();
        let mut pipe_error = None;
        let mut publish = |decoded: Frame, _: &Metrics| {
            if unsafe {
                beam_copy_preview(
                    decoded.0.as_ptr(),
                    frame.as_mut_ptr(),
                    PREVIEW_WIDTH,
                    PREVIEW_HEIGHT,
                )
            } && let Err(error) = stdout.write_all(&frame).and_then(|()| stdout.flush())
            {
                pipe_error = Some(error);
                transport::cancel();
            }
        };
        let result = decoder.run_session(request, None, Some(&mut publish), None);
        finished.store(true, Ordering::Release);
        monitor.thread().unpark();
        if parent_gone.load(Ordering::Acquire) {
            return Ok(());
        }
        result?;
        Err(pipe_error.unwrap_or_else(|| io::Error::other("Поток миниатюры завершился")))
    })
}

pub(super) fn upload(window: *mut c_void, frame: &[u8]) -> bool {
    frame.len() == PREVIEW_BYTES
        && unsafe { beam_window_preview(window, frame.as_ptr(), PREVIEW_WIDTH, PREVIEW_HEIGHT) }
}

pub(super) fn place(window: *mut c_void, rect: Option<[f32; 4]>, opacity: u8) {
    if let Some([x, y, w, h]) = rect {
        unsafe { beam_window_preview_rect(window, x, y, w, h, opacity) };
    } else {
        unsafe { beam_window_preview_rect(window, 0.0, 0.0, 0.0, 0.0, 0) };
    }
}

pub(super) fn clear(window: *mut c_void) {
    unsafe { beam_window_preview(window, ptr::null(), 0, 0) };
}
