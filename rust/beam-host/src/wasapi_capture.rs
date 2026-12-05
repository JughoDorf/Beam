use std::{
    collections::VecDeque,
    ffi::c_void,
    iter, ptr, slice,
    time::{Duration, Instant},
};

use windows::{
    Win32::{
        Foundation::{E_INVALIDARG, E_OUTOFMEMORY, E_POINTER, HANDLE as WinHandle},
        Media::Audio::{
            AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY, AUDCLNT_BUFFERFLAGS_SILENT,
            AUDCLNT_E_BUFFER_ERROR, AUDCLNT_E_DEVICE_INVALIDATED, AUDCLNT_E_RESOURCES_INVALIDATED,
            AUDCLNT_S_BUFFER_EMPTY, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK, AUDCLNT_STREAMFLAGS_LOOPBACK,
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, IAudioCaptureClient, IAudioClient, IMMDevice,
            WAVEFORMATEXTENSIBLE,
        },
        System::Com::{CLSCTX_ALL, CoTaskMemFree},
    },
    core::{Error, HRESULT, Interface, Result},
};
use windows_sys::Win32::{
    Foundation::{CloseHandle, HANDLE, WAIT_OBJECT_0, WAIT_TIMEOUT},
    System::Threading::{CreateEventW, WaitForSingleObject},
};

const OK: HRESULT = HRESULT(0);
const WAVE_FORMAT_EXTENSIBLE: u16 = 0xfffe;

struct Event(HANDLE);

impl Event {
    fn open() -> Result<Self> {
        let handle = unsafe { CreateEventW(ptr::null(), 0, 0, ptr::null()) };
        if handle.is_null() {
            return Err(Error::from_thread());
        }
        Ok(Self(handle))
    }
}

impl Drop for Event {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

struct Samples {
    queue: VecDeque<f32>,
    limit: usize,
}

#[derive(Clone, Copy)]
enum Overflow {
    CompletePending,
    KeepLatest,
}

impl Samples {
    fn new(limit: usize) -> Result<Self> {
        let mut queue = VecDeque::new();
        queue
            .try_reserve_exact(limit)
            .map_err(|_| Error::from_hresult(E_OUTOFMEMORY))?;
        Ok(Self { queue, limit })
    }

    fn append(
        &mut self,
        samples: impl Iterator<Item = f32>,
        count: usize,
        overflow: Overflow,
    ) -> usize {
        if count > self.limit - self.queue.len() && matches!(overflow, Overflow::KeepLatest) {
            let skip = count.saturating_sub(self.limit);
            let discarded = self.queue.len() + skip;
            self.queue.clear();
            self.queue.extend(samples.skip(skip).take(self.limit));
            return discarded;
        }
        let accepted = count.min(self.limit - self.queue.len());
        self.queue.extend(samples.take(accepted));
        count - accepted
    }

    fn take(&mut self, output: &mut [f32]) {
        let (first, second) = self.queue.as_slices();
        let (head, tail) = output.split_at_mut(first.len().min(output.len()));
        head.copy_from_slice(&first[..head.len()]);
        tail.copy_from_slice(&second[..tail.len()]);
        self.queue.drain(..output.len());
    }
}

pub struct Capture {
    endpoint: IAudioClient,
    reader: IAudioCaptureClient,
    event: Event,
    samples: Samples,
    channels: usize,
    timeout: Duration,
    overflow: Overflow,
    started: bool,
}

#[repr(C)]
pub struct OpenReport {
    code: HRESULT,
    mix_rate: u32,
    mix_bits: u32,
}

#[repr(C)]
pub struct SampleReport {
    code: HRESULT,
    discarded_frames: u32,
    discontinuities: u32,
}

#[repr(i32)]
pub enum CaptureStatus {
    Ok = 0,
    Reopen = 1,
    Timeout = 2,
    Error = 4,
}

impl Capture {
    fn open(
        device: &IMMDevice,
        format: &mut WAVEFORMATEXTENSIBLE,
        frame_size: u32,
        report: &mut OpenReport,
    ) -> Result<Self> {
        let channels = usize::from(format.Format.nChannels);
        if channels == 0
            || frame_size == 0
            || usize::from(format.Format.nBlockAlign) != channels * size_of::<f32>()
        {
            return Err(Error::from_hresult(E_INVALIDARG));
        }
        let endpoint: IAudioClient = unsafe { device.Activate(CLSCTX_ALL, None)? };
        let mix = unsafe { endpoint.GetMixFormat()? };
        if mix.is_null() {
            return Err(Error::from_hresult(E_POINTER));
        }
        let descriptor = unsafe { mix.read() };
        if descriptor.nChannels == format.Format.nChannels
            && descriptor.wFormatTag == WAVE_FORMAT_EXTENSIBLE
            && descriptor.cbSize >= 22
        {
            format.dwChannelMask =
                unsafe { mix.cast::<WAVEFORMATEXTENSIBLE>().read() }.dwChannelMask;
        }
        report.mix_rate = descriptor.nSamplesPerSec;
        report.mix_bits = u32::from(descriptor.wBitsPerSample);
        unsafe { CoTaskMemFree(Some(mix.cast())) };
        initialize_loopback(&endpoint, format)?;
        let frames = unsafe { endpoint.GetBufferSize()? };
        let capacity = (frames.max(frame_size) as usize)
            .checked_mul(2 * channels)
            .ok_or_else(|| Error::from_hresult(E_OUTOFMEMORY))?;
        let mut period = 0;
        unsafe { endpoint.GetDevicePeriod(Some(&mut period), None)? };
        // Preserve the existing wait budget of ten device periods. WASAPI
        // reports one device period in 100-nanosecond units.
        let timeout =
            Duration::from_millis((period / 1_000).clamp(1, i64::from(u32::MAX) - 1) as u64);
        Self::from_endpoint(
            endpoint,
            channels,
            capacity,
            timeout,
            Overflow::CompletePending,
        )
    }

    pub(crate) fn for_process(
        endpoint: IAudioClient,
        format: &WAVEFORMATEXTENSIBLE,
    ) -> Result<Self> {
        initialize_loopback(&endpoint, format)?;
        let channels = usize::from(format.Format.nChannels);
        let capacity = format.Format.nSamplesPerSec as usize / 10 * channels;
        Self::from_endpoint(
            endpoint,
            channels,
            capacity,
            Duration::from_millis(40),
            Overflow::KeepLatest,
        )
    }

    fn from_endpoint(
        endpoint: IAudioClient,
        channels: usize,
        capacity: usize,
        timeout: Duration,
        overflow: Overflow,
    ) -> Result<Self> {
        let event = Event::open()?;
        let reader = unsafe { endpoint.GetService()? };
        unsafe { endpoint.SetEventHandle(WinHandle(event.0))? };
        Ok(Self {
            endpoint,
            reader,
            event,
            samples: Samples::new(capacity)?,
            channels,
            timeout,
            overflow,
            started: false,
        })
    }

    pub(crate) fn start(&mut self) -> Result<()> {
        unsafe { self.endpoint.Start()? };
        self.started = true;
        Ok(())
    }

    fn read_packet(&mut self, report: &mut SampleReport) -> Result<bool> {
        let mut data = ptr::null_mut();
        let mut frames = 0;
        let mut flags = 0;
        let code = unsafe {
            (self.reader.vtable().GetBuffer)(
                self.reader.as_raw(),
                &mut data,
                &mut frames,
                &mut flags,
                ptr::null_mut(),
                ptr::null_mut(),
            )
        };
        if matches!(code, AUDCLNT_S_BUFFER_EMPTY | AUDCLNT_E_BUFFER_ERROR) {
            return Ok(false);
        }
        code.ok()?;
        if frames == 0 {
            return Ok(false);
        }
        let count = frames as usize * self.channels;
        let copied = if flags & AUDCLNT_BUFFERFLAGS_SILENT.0 as u32 != 0 {
            Ok(self.samples.append(iter::repeat(0.0), count, self.overflow))
        } else if data.is_null() {
            Err(Error::from_hresult(E_POINTER))
        } else {
            let data = data.cast::<f32>();
            let dropped = if data.is_aligned() {
                let pcm = unsafe { slice::from_raw_parts(data, count) };
                self.samples
                    .append(pcm.iter().copied(), count, self.overflow)
            } else {
                self.samples.append(
                    (0..count).map(|i| unsafe { data.add(i).read_unaligned() }),
                    count,
                    self.overflow,
                )
            };
            Ok(dropped)
        };
        unsafe { self.reader.ReleaseBuffer(frames)? };
        let dropped = copied? / self.channels;
        report.discarded_frames = report.discarded_frames.saturating_add(dropped as u32);
        if flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY.0 as u32 != 0 {
            report.discontinuities = report.discontinuities.saturating_add(1);
        }
        Ok(true)
    }

    fn sample(&mut self, output: &mut [f32], report: &mut SampleReport) -> Result<bool> {
        if !self.started || output.len() > self.samples.limit || output.len() % self.channels != 0 {
            return Err(Error::from_hresult(E_INVALIDARG));
        }
        let started = Instant::now();
        while self.samples.queue.len() < output.len() {
            if self.read_packet(report)? {
                continue;
            }
            let remaining = self.timeout.saturating_sub(started.elapsed());
            if remaining.is_zero() {
                return Ok(false);
            }
            let wait_ms = remaining.as_nanos().div_ceil(1_000_000) as u32;
            match unsafe { WaitForSingleObject(self.event.0, wait_ms) } {
                // Check the device again at the deadline. A packet may have
                // arrived between the wait expiring and this thread running.
                WAIT_OBJECT_0 | WAIT_TIMEOUT => (),
                _ => return Err(Error::from_thread()),
            }
        }
        self.samples.take(output);
        Ok(true)
    }

    pub(crate) fn process_sample(&mut self, output: &mut [f32]) -> Result<bool> {
        self.sample(
            output,
            &mut SampleReport {
                code: OK,
                discarded_frames: 0,
                discontinuities: 0,
            },
        )
    }
}

fn initialize_loopback(endpoint: &IAudioClient, format: &WAVEFORMATEXTENSIBLE) -> Result<()> {
    unsafe {
        endpoint.Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK
                | AUDCLNT_STREAMFLAGS_EVENTCALLBACK
                | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            0,
            0,
            &raw const format.Format,
            None,
        )
    }
}

impl Drop for Capture {
    fn drop(&mut self) {
        if self.started {
            let _ = unsafe { self.endpoint.Stop() };
        }
    }
}

/// # Safety
/// The COM endpoint is a live IMMDevice. The format is an initialized
/// 32-bit float WAVEFORMATEXTENSIBLE. Both output buffers are writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wasapi_open(
    device: *mut c_void,
    format: &mut WAVEFORMATEXTENSIBLE,
    frame_size: u32,
    report: &mut OpenReport,
) -> *mut Capture {
    *report = OpenReport {
        code: E_POINTER,
        mix_rate: 0,
        mix_bits: 0,
    };
    let Some(device) = (unsafe { IMMDevice::from_raw_borrowed(&device) }) else {
        return ptr::null_mut();
    };
    match Capture::open(device, format, frame_size, report) {
        Ok(capture) => {
            report.code = OK;
            Box::into_raw(Box::new(capture))
        }
        Err(error) => {
            report.code = error.code();
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_wasapi_start(capture: &mut Capture) -> HRESULT {
    capture.start().map_or_else(|error| error.code(), |()| OK)
}

/// # Safety
/// This call runs on the capture thread. PCM is writable for `count` samples.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wasapi_sample(
    capture: &mut Capture,
    pcm: *mut f32,
    count: usize,
    report: &mut SampleReport,
) -> CaptureStatus {
    *report = SampleReport {
        code: OK,
        discarded_frames: 0,
        discontinuities: 0,
    };
    if count == 0 {
        return CaptureStatus::Ok;
    }
    if pcm.is_null() || count > capture.samples.limit {
        report.code = E_INVALIDARG;
        return CaptureStatus::Error;
    }
    let pcm = unsafe { slice::from_raw_parts_mut(pcm, count) };
    match capture.sample(pcm, report) {
        Ok(true) => CaptureStatus::Ok,
        Ok(false) => CaptureStatus::Timeout,
        Err(error) => {
            report.code = error.code();
            if matches!(
                report.code,
                AUDCLNT_E_DEVICE_INVALIDATED | AUDCLNT_E_RESOURCES_INVALIDATED
            ) {
                CaptureStatus::Reopen
            } else {
                CaptureStatus::Error
            }
        }
    }
}

/// # Safety
/// This is the last use of a capture returned by beam_wasapi_open. Stop it
/// on the owning audio thread while the COM apartment is still initialized.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_wasapi_close(capture: *mut Capture) {
    drop(unsafe { Box::from_raw(capture) });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reassembles_pcm_across_packet_boundaries_without_moving_the_tail() {
        let mut ring = Samples::new(6).unwrap();
        let mut block = [0.0; 4];
        assert_eq!(
            ring.append(
                [1., 2., 3., 4., 5., 6.].into_iter(),
                6,
                Overflow::CompletePending
            ),
            0
        );
        ring.take(&mut block);
        assert_eq!(block, [1., 2., 3., 4.]);
        assert_eq!(
            ring.append([7., 8., 9., 10.].into_iter(), 4, Overflow::CompletePending),
            0
        );
        ring.take(&mut block);
        assert_eq!(block, [5., 6., 7., 8.]);
        assert_eq!(
            ring.append(iter::repeat(0.0), 4, Overflow::CompletePending),
            0
        );
        ring.take(&mut block);
        assert_eq!(block, [9., 10., 0., 0.]);
    }

    #[test]
    fn capture_queue_caps_buffered_samples_at_its_configured_size() {
        let mut ring = Samples::new(4).unwrap();
        assert_eq!(
            ring.append([1., 2.].into_iter(), 2, Overflow::CompletePending),
            0
        );
        assert_eq!(
            ring.append([3., 4., 5., 6.].into_iter(), 4, Overflow::CompletePending),
            2
        );
        let mut block = [0.0; 4];
        ring.take(&mut block);
        assert_eq!(block, [1., 2., 3., 4.]);
        assert!(ring.queue.is_empty());
    }

    #[test]
    fn filtered_capture_keeps_the_newest_audio_on_overflow() {
        let mut ring = Samples::new(4).unwrap();
        ring.append([1., 2.].into_iter(), 2, Overflow::KeepLatest);
        assert_eq!(
            ring.append(
                [3., 4., 5., 6., 7., 8.].into_iter(),
                6,
                Overflow::KeepLatest
            ),
            4
        );
        let mut block = [0.0; 4];
        ring.take(&mut block);
        assert_eq!(block, [5., 6., 7., 8.]);
    }
}
