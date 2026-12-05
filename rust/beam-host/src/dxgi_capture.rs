use std::{ffi::c_void, ptr, slice, thread, time::Duration};

use windows::{
    Win32::{
        Foundation::{E_ACCESSDENIED, E_INVALIDARG, E_POINTER, WAIT_ABANDONED},
        Graphics::{
            Direct3D::{
                D3D_DRIVER_TYPE_UNKNOWN, D3D_FEATURE_LEVEL, D3D_FEATURE_LEVEL_9_1,
                D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_10_0,
                D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1,
            },
            Direct3D11::{
                D3D11_CREATE_DEVICE_FLAG, D3D11_SDK_VERSION, D3D11CreateDevice, ID3D11Device,
                ID3D11DeviceContext,
            },
            Dxgi::{
                Common::DXGI_FORMAT, DXGI_ERROR_ACCESS_DENIED, DXGI_ERROR_ACCESS_LOST,
                DXGI_ERROR_INVALID_CALL, DXGI_ERROR_NOT_FOUND, DXGI_ERROR_WAIT_TIMEOUT,
                DXGI_OUTDUPL_DESC, DXGI_OUTDUPL_FRAME_INFO, DXGI_OUTDUPL_POINTER_SHAPE_INFO,
                DXGI_OUTPUT_DESC, IDXGIAdapter1, IDXGIFactory1, IDXGIOutput, IDXGIOutput1,
                IDXGIOutput5, IDXGIOutputDuplication,
            },
        },
    },
    core::{Error, HRESULT, IUnknown, Interface, Result},
};

const OK: HRESULT = HRESULT(0);
const INVALID_DESKTOP: HRESULT = HRESULT(WAIT_ABANDONED.0 as i32);

#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Status {
    Ok,
    Reopen,
    Timeout,
    Error,
}

#[repr(C)]
pub struct FrameResult {
    status: Status,
    acquire: HRESULT,
    release: HRESULT,
}

impl FrameResult {
    fn acquired(acquire: HRESULT, release: HRESULT) -> Self {
        let status = match acquire {
            OK => Status::Ok,
            DXGI_ERROR_WAIT_TIMEOUT => Status::Timeout,
            INVALID_DESKTOP | DXGI_ERROR_ACCESS_LOST | DXGI_ERROR_ACCESS_DENIED => Status::Reopen,
            _ => Status::Error,
        };
        Self {
            status,
            acquire,
            release,
        }
    }

    fn released(release: HRESULT) -> Self {
        let status = match release {
            OK | DXGI_ERROR_INVALID_CALL => Status::Ok,
            DXGI_ERROR_ACCESS_LOST => Status::Reopen,
            _ => Status::Error,
        };
        Self {
            status,
            acquire: OK,
            release,
        }
    }
}

#[repr(u32)]
enum OpenPath {
    QueryOutput,
    DuplicateOutput,
    DuplicateOutput1,
    NoFormats,
}

#[repr(C)]
pub struct OpenResult {
    path: OpenPath,
    code: HRESULT,
}

pub struct Duplication {
    output: IDXGIOutputDuplication,
    holding_frame: bool,
}

impl Duplication {
    fn release(&mut self) -> FrameResult {
        if !std::mem::take(&mut self.holding_frame) {
            return FrameResult::released(OK);
        }
        let code = unsafe { (self.output.vtable().ReleaseFrame)(self.output.as_raw()) };
        FrameResult::released(code)
    }
}

impl Drop for Duplication {
    fn drop(&mut self) {
        self.release();
    }
}

fn open_with_retry(
    sync_desktop: Option<unsafe extern "C" fn()>,
    mut open: impl FnMut() -> Result<IDXGIOutputDuplication>,
) -> Result<IDXGIOutputDuplication> {
    for attempt in 0..2 {
        if let Some(sync) = sync_desktop {
            unsafe { sync() };
        }
        match open() {
            Ok(output) => return Ok(output),
            Err(error) if sync_desktop.is_none() && error.code() == E_ACCESSDENIED => {
                return Err(error);
            }
            Err(error) => {
                thread::sleep(Duration::from_millis(200));
                // Try again after a mode change, without downgrading the capture format.
                if attempt == 1 {
                    return Err(error);
                }
            }
        }
    }
    unreachable!()
}

struct GraphicsDevice {
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    level: D3D_FEATURE_LEVEL,
}

impl GraphicsDevice {
    fn create(adapter: &IDXGIAdapter1, flags: u32) -> Result<Self> {
        let mut device = None;
        let mut context = None;
        let mut level = D3D_FEATURE_LEVEL::default();
        unsafe {
            D3D11CreateDevice(
                adapter,
                D3D_DRIVER_TYPE_UNKNOWN,
                Default::default(),
                D3D11_CREATE_DEVICE_FLAG(flags),
                Some(&[
                    D3D_FEATURE_LEVEL_11_1,
                    D3D_FEATURE_LEVEL_11_0,
                    D3D_FEATURE_LEVEL_10_1,
                    D3D_FEATURE_LEVEL_10_0,
                    D3D_FEATURE_LEVEL_9_3,
                    D3D_FEATURE_LEVEL_9_2,
                    D3D_FEATURE_LEVEL_9_1,
                ]),
                D3D11_SDK_VERSION,
                Some(&mut device),
                Some(&mut level),
                Some(&mut context),
            )?
        };
        Ok(Self {
            device: device.ok_or_else(|| Error::from_hresult(E_POINTER))?,
            context: context.ok_or_else(|| Error::from_hresult(E_POINTER))?,
            level,
        })
    }
}

struct CaptureOutput {
    adapter: IDXGIAdapter1,
    output: IDXGIOutput,
    desc: DXGI_OUTPUT_DESC,
    graphics: GraphicsDevice,
}

fn name_matches(candidate: &[u16], requested: &[u16]) -> bool {
    requested.is_empty() || candidate.split(|&unit| unit == 0).next() == Some(requested)
}

fn select_output(
    factory: &IDXGIFactory1,
    adapter_name: &[u16],
    output_name: &[u16],
    flags: u32,
    sync_desktop: unsafe extern "C" fn(),
) -> Result<CaptureOutput> {
    let mut last_error = Error::from_hresult(DXGI_ERROR_NOT_FOUND);
    'adapters: for index in 0.. {
        let adapter = match unsafe { factory.EnumAdapters1(index) } {
            Ok(adapter) => adapter,
            Err(error) if error.code() == DXGI_ERROR_NOT_FOUND => break,
            Err(error) => return Err(error),
        };
        if !adapter_name.is_empty()
            && !name_matches(&unsafe { adapter.GetDesc1()? }.Description, adapter_name)
        {
            continue;
        }
        let mut graphics = None;
        for index in 0.. {
            let output = match unsafe { adapter.EnumOutputs(index) } {
                Ok(output) => output,
                Err(error) if error.code() == DXGI_ERROR_NOT_FOUND => break,
                Err(error) => return Err(error),
            };
            let desc = match unsafe { output.GetDesc() } {
                Ok(desc) => desc,
                Err(error) => {
                    last_error = error;
                    continue;
                }
            };
            if !desc.AttachedToDesktop.as_bool() || !name_matches(&desc.DeviceName, output_name) {
                continue;
            }
            let device = match &graphics {
                Some(graphics) => graphics,
                None => match GraphicsDevice::create(&adapter, flags) {
                    Ok(device) => graphics.insert(device),
                    Err(error) => {
                        last_error = error;
                        continue 'adapters;
                    }
                },
            };
            let probe = output.cast::<IDXGIOutput1>().and_then(|output| {
                open_with_retry(Some(sync_desktop), || unsafe {
                    output.DuplicateOutput(&device.device)
                })
            });
            match probe {
                Ok(probe) => {
                    // Destroy the temporary duplication before the selected
                    // device is handed to the real WGC or DDA capture.
                    drop(probe);
                    return Ok(CaptureOutput {
                        adapter,
                        output,
                        desc,
                        graphics: graphics.expect("validated capture device"),
                    });
                }
                Err(error) => last_error = error,
            }
        }
    }
    Err(last_error)
}

#[repr(C)]
pub struct SelectedOutput {
    adapter: *mut c_void,
    output: *mut c_void,
    device: *mut c_void,
    context: *mut c_void,
    level: D3D_FEATURE_LEVEL,
    desc: DXGI_OUTPUT_DESC,
}
#[cfg(target_pointer_width = "64")]
const _: () = assert!(std::mem::offset_of!(SelectedOutput, desc) == 40);

/// # Safety
/// Factory is a live borrowed interface. Both name arrays are valid for their
/// lengths, selection is writable, and the synchronous callback cannot unwind.
/// On success all returned COM pointers are owned by the caller.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_select_output(
    factory: *mut c_void,
    adapter_name: *const u16,
    adapter_length: usize,
    output_name: *const u16,
    output_length: usize,
    flags: u32,
    sync_desktop: unsafe extern "C" fn(),
    selection: *mut SelectedOutput,
) -> HRESULT {
    let Some(factory) = (unsafe { IDXGIFactory1::from_raw_borrowed(&factory) }) else {
        return E_POINTER;
    };
    let adapter_name = unsafe { slice::from_raw_parts(adapter_name, adapter_length) };
    let output_name = unsafe { slice::from_raw_parts(output_name, output_length) };
    match select_output(factory, adapter_name, output_name, flags, sync_desktop) {
        Ok(chosen) => {
            unsafe {
                selection.write(SelectedOutput {
                    adapter: chosen.adapter.into_raw(),
                    output: chosen.output.into_raw(),
                    device: chosen.graphics.device.into_raw(),
                    context: chosen.graphics.context.into_raw(),
                    level: chosen.graphics.level,
                    desc: chosen.desc,
                })
            };
            OK
        }
        Err(error) => error.code(),
    }
}

/// # Safety
/// Output and device are borrowed COM interfaces. The optional format array
/// and both out parameters are valid for the call. The desktop callback is
/// synchronous and must not unwind. The caller owns the non-null result.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_open(
    output: *mut c_void,
    device: *mut c_void,
    formats: *const DXGI_FORMAT,
    format_count: u32,
    sync_desktop: unsafe extern "C" fn(),
    desc: *mut DXGI_OUTDUPL_DESC,
    result: &mut OpenResult,
) -> *mut Duplication {
    *result = OpenResult {
        path: OpenPath::QueryOutput,
        code: E_POINTER,
    };
    let (Some(output), Some(device)) =
        (unsafe { IDXGIOutput::from_raw_borrowed(&output) }, unsafe {
            IUnknown::from_raw_borrowed(&device)
        })
    else {
        return ptr::null_mut();
    };

    let capture = if let Ok(output) = output.cast::<IDXGIOutput5>() {
        if format_count == 0 {
            *result = OpenResult {
                path: OpenPath::NoFormats,
                code: E_INVALIDARG,
            };
            return ptr::null_mut();
        }
        result.path = OpenPath::DuplicateOutput1;
        let formats = unsafe { slice::from_raw_parts(formats, format_count as usize) };
        open_with_retry(Some(sync_desktop), || unsafe {
            output.DuplicateOutput1(device, 0, formats)
        })
    } else {
        let output = match output.cast::<IDXGIOutput1>() {
            Ok(output) => output,
            Err(error) => {
                result.code = error.code();
                return ptr::null_mut();
            }
        };
        result.path = OpenPath::DuplicateOutput;
        open_with_retry(Some(sync_desktop), || unsafe {
            output.DuplicateOutput(device)
        })
    };
    match capture {
        Ok(output) => {
            unsafe { desc.write(output.GetDesc()) };
            result.code = OK;
            Box::into_raw(Box::new(Duplication {
                output,
                holding_frame: false,
            }))
        }
        Err(error) => {
            result.code = error.code();
            ptr::null_mut()
        }
    }
}

/// # Safety
/// Output and device are borrowed COM interfaces. A desktop callback, if
/// supplied, runs synchronously and may not unwind.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_probe(
    output: *mut c_void,
    device: *mut c_void,
    sync_desktop: Option<unsafe extern "C" fn()>,
) -> OpenResult {
    let (Some(output), Some(device)) =
        (unsafe { IDXGIOutput::from_raw_borrowed(&output) }, unsafe {
            IUnknown::from_raw_borrowed(&device)
        })
    else {
        return OpenResult {
            path: OpenPath::QueryOutput,
            code: E_POINTER,
        };
    };
    let output = match output.cast::<IDXGIOutput1>() {
        Ok(output) => output,
        Err(error) => {
            return OpenResult {
                path: OpenPath::QueryOutput,
                code: error.code(),
            };
        }
    };
    let code = open_with_retry(sync_desktop, || unsafe { output.DuplicateOutput(device) })
        .map_or_else(|error| error.code(), |_| OK);
    OpenResult {
        path: OpenPath::DuplicateOutput,
        code,
    }
}

/// # Safety
/// This capture is used exclusively by its capture thread. Both output
/// pointers are writable. The returned resource is an owned COM reference.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_next(
    capture: &mut Duplication,
    timeout_ms: u32,
    info: *mut DXGI_OUTDUPL_FRAME_INFO,
    resource: *mut *mut c_void,
) -> FrameResult {
    let release = capture.release();
    if release.status != Status::Ok {
        return release;
    }
    // The raw HRESULT also distinguishes WAIT_ABANDONED from S_OK.
    let status = unsafe {
        (capture.output.vtable().AcquireNextFrame)(
            capture.output.as_raw(),
            timeout_ms,
            info,
            resource,
        )
    };
    capture.holding_frame = status == OK;
    FrameResult::acquired(status, release.release)
}

/// # Safety
/// Capture is used exclusively by its capture thread. Windows writes the
/// cursor image to buffer and reports its dimensions and required length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_cursor(
    capture: &mut Duplication,
    size: u32,
    buffer: *mut c_void,
    required: *mut u32,
    info: *mut DXGI_OUTDUPL_POINTER_SHAPE_INFO,
) -> HRESULT {
    unsafe {
        (capture.output.vtable().GetFramePointerShape)(
            capture.output.as_raw(),
            size,
            buffer,
            required,
            info,
        )
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_dxgi_release_frame(capture: &mut Duplication) -> FrameResult {
    capture.release()
}

/// # Safety
/// The capture was created by beam_dxgi_open and will no longer be used.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_dxgi_close(capture: *mut Duplication) {
    drop(unsafe { Box::from_raw(capture) });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dxgi_device_names_require_a_complete_match_or_an_empty_filter() {
        let output: Vec<u16> = r"\\.\DISPLAY10".encode_utf16().chain([0, 0, 0]).collect();
        assert!(name_matches(&output, &[]));
        assert!(name_matches(
            &output,
            &r"\\.\DISPLAY10".encode_utf16().collect::<Vec<_>>()
        ));
        assert!(!name_matches(
            &output,
            &r"\\.\DISPLAY1".encode_utf16().collect::<Vec<_>>()
        ));
    }

    #[test]
    fn dxgi_distinguishes_idle_capture_from_lost_desktop() {
        for (acquire, expected) in [
            (OK, Status::Ok),
            (DXGI_ERROR_WAIT_TIMEOUT, Status::Timeout),
            (DXGI_ERROR_ACCESS_LOST, Status::Reopen),
            (DXGI_ERROR_ACCESS_DENIED, Status::Reopen),
            (INVALID_DESKTOP, Status::Reopen),
            (E_INVALIDARG, Status::Error),
        ] {
            assert_eq!(FrameResult::acquired(acquire, OK).status, expected);
        }
        for (release, expected) in [
            (OK, Status::Ok),
            (DXGI_ERROR_INVALID_CALL, Status::Ok),
            (DXGI_ERROR_ACCESS_LOST, Status::Reopen),
            (E_INVALIDARG, Status::Error),
        ] {
            assert_eq!(FrameResult::released(release).status, expected);
        }
    }
}
