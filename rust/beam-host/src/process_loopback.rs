use std::{
    mem::ManuallyDrop,
    ptr, slice,
    sync::{Arc, Condvar, Mutex},
    time::{Duration, Instant},
};

use windows::{
    Win32::{
        Foundation::{E_INVALIDARG, E_POINTER},
        Media::Audio::{
            AUDIOCLIENT_ACTIVATION_PARAMS, AUDIOCLIENT_ACTIVATION_PARAMS_0,
            AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK, AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS,
            ActivateAudioInterfaceAsync, IActivateAudioInterfaceAsyncOperation,
            IActivateAudioInterfaceCompletionHandler,
            IActivateAudioInterfaceCompletionHandler_Impl, IAudioClient,
            PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE,
            PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE, WAVEFORMATEX, WAVEFORMATEXTENSIBLE,
            WAVEFORMATEXTENSIBLE_0,
        },
        System::{
            Com::{
                BLOB, IAgileObject, IAgileObject_Impl,
                StructuredStorage::{
                    PROPVARIANT, PROPVARIANT_0, PROPVARIANT_0_0, PROPVARIANT_0_0_0,
                },
            },
            Variant::VT_BLOB,
        },
    },
    core::{Error, GUID, HRESULT, Interface, Ref, Result, implement, w},
};
use windows_sys::Win32::{
    Foundation::{
        CloseHandle, ERROR_NOT_FOUND, ERROR_TIMEOUT, FILETIME, HANDLE, WAIT_OBJECT_0, WAIT_TIMEOUT,
    },
    System::Threading::{
        GetProcessTimes, OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE,
        WaitForSingleObject,
    },
};

use crate::{audio_devices::Apartment, wasapi_capture::Capture};

const OK: HRESULT = HRESULT(0);
const NO_AUDIO: HRESULT = HRESULT(1);
const RATE: u32 = 48_000;

struct Process(HANDLE);

impl Process {
    fn open(pid: u32, expected_created: u64) -> Result<Self> {
        let handle = unsafe {
            OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE,
                0,
                pid,
            )
        };
        if handle.is_null() {
            return Err(Error::from_thread());
        }
        let process = Self(handle);
        let (mut created, mut exited, mut kernel, mut user) = (
            FILETIME::default(),
            FILETIME::default(),
            FILETIME::default(),
            FILETIME::default(),
        );
        if unsafe { GetProcessTimes(handle, &mut created, &mut exited, &mut kernel, &mut user) }
            == 0
        {
            return Err(Error::from_thread());
        }
        let identity = u64::from(created.dwHighDateTime) << 32 | u64::from(created.dwLowDateTime);
        if expected_created != 0 && identity != expected_created {
            return Err(Error::from_hresult(HRESULT::from_win32(ERROR_NOT_FOUND)));
        }
        process.check_alive()?;
        Ok(process)
    }

    fn check_alive(&self) -> Result<()> {
        match unsafe { WaitForSingleObject(self.0, 0) } {
            WAIT_TIMEOUT => Ok(()),
            WAIT_OBJECT_0 => Err(Error::from_hresult(HRESULT::from_win32(ERROR_NOT_FOUND))),
            _ => Err(Error::from_thread()),
        }
    }
}

impl Drop for Process {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

#[derive(Default)]
struct Signal {
    finished: Mutex<bool>,
    changed: Condvar,
}

#[implement(IActivateAudioInterfaceCompletionHandler, IAgileObject)]
struct Completion {
    signal: Arc<Signal>,
    // Keep the BLOB's payload alive even if activation finishes after a timeout.
    _params: Arc<AUDIOCLIENT_ACTIVATION_PARAMS>,
}

impl IAgileObject_Impl for Completion_Impl {}

impl IActivateAudioInterfaceCompletionHandler_Impl for Completion_Impl {
    fn ActivateCompleted(&self, _: Ref<IActivateAudioInterfaceAsyncOperation>) -> Result<()> {
        *self
            .signal
            .finished
            .lock()
            .expect("process audio activation") = true;
        self.signal.changed.notify_one();
        Ok(())
    }
}

fn activate(pid: u32, exclude: bool) -> Result<IAudioClient> {
    let params = Arc::new(AUDIOCLIENT_ACTIVATION_PARAMS {
        ActivationType: AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK,
        Anonymous: AUDIOCLIENT_ACTIVATION_PARAMS_0 {
            ProcessLoopbackParams: AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS {
                TargetProcessId: pid,
                ProcessLoopbackMode: if exclude {
                    PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE
                } else {
                    PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
                },
            },
        },
    });
    // This PROPVARIANT borrows an Arc allocation, so it must not call
    // PropVariantClear, which expects a COM-allocated BLOB.
    let blob = ManuallyDrop::new(PROPVARIANT {
        Anonymous: PROPVARIANT_0 {
            Anonymous: ManuallyDrop::new(PROPVARIANT_0_0 {
                vt: VT_BLOB,
                wReserved1: 0,
                wReserved2: 0,
                wReserved3: 0,
                Anonymous: PROPVARIANT_0_0_0 {
                    blob: BLOB {
                        cbSize: size_of::<AUDIOCLIENT_ACTIVATION_PARAMS>() as u32,
                        pBlobData: Arc::as_ptr(&params).cast_mut().cast(),
                    },
                },
            }),
        },
    });
    let signal = Arc::new(Signal::default());
    let completion: IActivateAudioInterfaceCompletionHandler = Completion {
        signal: Arc::clone(&signal),
        _params: params,
    }
    .into();
    let operation = unsafe {
        ActivateAudioInterfaceAsync(
            w!("VAD\\Process_Loopback"),
            &IAudioClient::IID,
            Some(&raw const *blob),
            &completion,
        )?
    };
    let finished = signal.finished.lock().expect("process audio activation");
    let (finished, _) = signal
        .changed
        .wait_timeout_while(finished, Duration::from_secs(5), |done| !*done)
        .expect("process audio activation");
    if !*finished {
        return Err(Error::from_hresult(HRESULT::from_win32(ERROR_TIMEOUT)));
    }
    drop(finished);

    // Obtain the COM audio client on the thread which will read it.
    let mut result = OK;
    let mut interface = None;
    unsafe { operation.GetActivateResult(&mut result, &mut interface)? };
    result.ok()?;
    interface
        .ok_or_else(|| Error::from_hresult(E_POINTER))?
        .cast()
}

fn pcm_format(channels: u16, mask: u32) -> WAVEFORMATEXTENSIBLE {
    let align = channels * size_of::<f32>() as u16;
    WAVEFORMATEXTENSIBLE {
        Format: WAVEFORMATEX {
            wFormatTag: 0xfffe,
            nChannels: channels,
            nSamplesPerSec: RATE,
            nAvgBytesPerSec: RATE * u32::from(align),
            nBlockAlign: align,
            wBitsPerSample: 32,
            cbSize: (size_of::<WAVEFORMATEXTENSIBLE>() - size_of::<WAVEFORMATEX>()) as u16,
        },
        Samples: WAVEFORMATEXTENSIBLE_0 {
            wValidBitsPerSample: 32,
        },
        dwChannelMask: mask,
        SubFormat: GUID::from_u128(0x00000003_0000_0010_8000_00aa00389b71),
    }
}

pub struct ProcessLoopback {
    capture: Capture,
    process: Process,
    max_samples: usize,
    _apartment: Apartment,
}

impl ProcessLoopback {
    fn start(
        pid: u32,
        channels: u32,
        rate: u32,
        exclude: bool,
        expected_created: u64,
    ) -> Result<Self> {
        let mask = match channels {
            2 => 0x03,
            6 => 0x3f,
            8 => 0x63f,
            _ => return Err(Error::from_hresult(E_INVALIDARG)),
        };
        if pid == 0 || rate != RATE {
            return Err(Error::from_hresult(E_INVALIDARG));
        }
        let apartment = Apartment::enter_mta()?;
        let process = Process::open(pid, expected_created)?;
        let audio = activate(pid, exclude)?;
        process.check_alive()?;
        let mut capture = Capture::for_process(audio, &pcm_format(channels as u16, mask))?;
        capture.start()?;
        Ok(Self {
            capture,
            process,
            max_samples: (rate / 10 * channels) as usize,
            _apartment: apartment,
        })
    }
}

/// # Safety
/// All operations for the returned capture use the same native audio thread.
#[unsafe(no_mangle)]
pub extern "C" fn beam_process_audio_start(
    pid: u32,
    channels: u32,
    rate: u32,
    exclude: bool,
    expected_created: u64,
    activation_ms: &mut u32,
    status: &mut HRESULT,
) -> *mut ProcessLoopback {
    let started = Instant::now();
    match ProcessLoopback::start(pid, channels, rate, exclude, expected_created) {
        Ok(capture) => {
            *activation_ms = started.elapsed().as_millis().min(u128::from(u32::MAX)) as u32;
            *status = OK;
            Box::into_raw(Box::new(capture))
        }
        Err(error) => {
            *status = error.code();
            ptr::null_mut()
        }
    }
}

/// # Safety
/// The bounded output buffer is writable and the client is used by its
/// original capture thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_process_audio_sample(
    capture: &mut ProcessLoopback,
    pcm: *mut f32,
    count: usize,
) -> HRESULT {
    if pcm.is_null() || count == 0 || count > capture.max_samples {
        return E_INVALIDARG;
    }
    if let Err(error) = capture.process.check_alive() {
        return error.code();
    }
    let output = unsafe { slice::from_raw_parts_mut(pcm, count) };
    match capture.capture.process_sample(output) {
        Ok(true) => match capture.process.check_alive() {
            Ok(()) => OK,
            Err(error) => {
                output.fill(0.0);
                error.code()
            }
        },
        Ok(false) => NO_AUDIO,
        Err(error) => error.code(),
    }
}

/// # Safety
/// The capture was created by beam_process_audio_start and is closed on
/// its original audio thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_process_audio_close(capture: *mut ProcessLoopback) {
    drop(unsafe { Box::from_raw(capture) });
}
