use crate::AudioLayout;
use std::{
    ffi::{CStr, c_char, c_int, c_void},
    ptr::{self, NonNull},
    sync::Mutex,
    time::Instant,
};

const SAMPLE_RATE: c_int = 48_000;
const FRAMES_PER_MS: c_int = SAMPLE_RATE / 1000;
const MAX_QUEUE_FRAMES: c_int = SAMPLE_RATE / 20;
const ADJUST_INTERVAL: c_int = SAMPLE_RATE / 10;
const MAX_RATE_INCREASE: f32 = 0.012;
const QUEUE_RATE_GAIN: f32 = 0.0008;
const CLOCK_DRIFT_GAIN: f32 = 0.00012;
const CLOCK_DRIFT_RELEASE_GAIN: f32 = 0.005;
const DEFAULT_PLAYBACK: u32 = 0xffff_ffff;
const SDL_AUDIO_S16LE: c_int = 0x8010;

#[repr(C)]
#[derive(Default)]
struct AudioSpec {
    format: c_int,
    channels: c_int,
    freq: c_int,
}

type AudioCallback = unsafe extern "C" fn(*mut c_void, *mut c_void, c_int, c_int);

unsafe extern "C" {
    fn opus_multistream_decoder_create(
        rate: c_int,
        channels: c_int,
        streams: c_int,
        coupled: c_int,
        mapping: *const u8,
        error: *mut c_int,
    ) -> *mut c_void;
    fn opus_multistream_decode(
        decoder: *mut c_void,
        data: *const u8,
        bytes: c_int,
        pcm: *mut i16,
        samples: c_int,
        fec: c_int,
    ) -> c_int;
    fn opus_multistream_decoder_destroy(decoder: *mut c_void);
    fn SDL_OpenAudioDeviceStream(
        device: u32,
        spec: *const AudioSpec,
        callback: Option<AudioCallback>,
        user_data: *mut c_void,
    ) -> *mut c_void;
    fn SDL_GetAudioStreamDevice(stream: *mut c_void) -> u32;
    fn SDL_GetAudioDeviceFormat(device: u32, spec: *mut AudioSpec, frames: *mut c_int) -> bool;
    fn SDL_ResumeAudioStreamDevice(stream: *mut c_void) -> bool;
    fn SDL_GetError() -> *const c_char;
    fn SDL_GetAudioStreamQueued(stream: *mut c_void) -> c_int;
    fn SDL_PutAudioStreamData(stream: *mut c_void, data: *const c_void, bytes: c_int) -> bool;
    fn SDL_DestroyAudioStream(stream: *mut c_void);
    fn SDL_SetAudioStreamGain(stream: *mut c_void, gain: f32) -> bool;
    fn SDL_SetAudioStreamFrequencyRatio(stream: *mut c_void, ratio: f32) -> bool;
    fn SDL_ClearAudioStream(stream: *mut c_void) -> bool;
}

struct Playback {
    decoder: NonNull<c_void>,
    output: Option<Output>,
    samples_per_frame: c_int,
    frame_bytes: c_int,
    pcm: Vec<i16>,
    queue_rate: QueueRate,
    last_packet: Option<Instant>,
}

struct Output {
    stream: NonNull<c_void>,
    period_ms: Option<f32>,
    channels: Option<u32>,
}

impl Output {
    fn open(channels: c_int, volume: u8) -> Result<Self, String> {
        let spec = AudioSpec {
            format: SDL_AUDIO_S16LE,
            channels,
            freq: SAMPLE_RATE,
        };
        let stream =
            unsafe { SDL_OpenAudioDeviceStream(DEFAULT_PLAYBACK, &spec, None, ptr::null_mut()) };
        let mut output = Self {
            stream: NonNull::new(stream).ok_or_else(sdl_error)?,
            period_ms: None,
            channels: None,
        };
        let mut format = AudioSpec::default();
        let mut frames = 0;
        let known_format = unsafe {
            SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &mut format, &mut frames)
        };
        output.period_ms = (known_format && format.freq > 0 && frames > 0)
            .then(|| frames as f32 * 1000.0 / format.freq as f32);
        output.channels = (known_format && format.channels > 0).then_some(format.channels as u32);
        if !unsafe {
            SDL_SetAudioStreamGain(stream, f32::from(volume) / 100.0)
                && SDL_ResumeAudioStreamDevice(stream)
        } {
            return Err(sdl_error());
        }
        Ok(output)
    }

    fn as_ptr(&self) -> *mut c_void {
        self.stream.as_ptr()
    }
}

pub(super) fn sdl_error() -> String {
    unsafe { CStr::from_ptr(SDL_GetError()) }
        .to_string_lossy()
        .into_owned()
}

impl Drop for Output {
    fn drop(&mut self) {
        unsafe { SDL_DestroyAudioStream(self.as_ptr()) }
    }
}

struct QueueRate {
    target_ms: f32,
    average_ms: f32,
    elapsed_samples: c_int,
    clock_drift: f32,
    ratio: f32,
}

impl QueueRate {
    fn new(device_period_ms: Option<f32>) -> Self {
        // The device consumes audio in chunks, so account for its sawtooth
        // queue depth. 480 frames at 48 kHz gives a 12 ms depth target.
        let period = device_period_ms.unwrap_or(20.0);
        Self {
            target_ms: (period * 0.75 + 4.5).clamp(10.0, 24.0),
            average_ms: 0.0,
            elapsed_samples: 0,
            clock_drift: 0.0,
            ratio: 1.0,
        }
    }
    fn observe(&mut self, queued_frames: c_int, samples: c_int) -> Option<f32> {
        let depth_ms = queued_frames as f32 / FRAMES_PER_MS as f32;
        // Follow sustained queue growth over about 250 ms, ignoring short bursts.
        self.average_ms +=
            (depth_ms - self.average_ms) * samples as f32 / (SAMPLE_RATE / 4 + samples) as f32;
        self.elapsed_samples += samples;
        if self.elapsed_samples < ADJUST_INTERVAL {
            return None;
        }
        self.elapsed_samples %= ADJUST_INTERVAL;
        let error_ms = self.average_ms - self.target_ms;
        // Keep the correction needed for a steady clock mismatch even after
        // the queue returns to its target. Release it quickly on a low queue.
        let drift_gain = if error_ms < 0.0 {
            CLOCK_DRIFT_RELEASE_GAIN
        } else {
            CLOCK_DRIFT_GAIN
        };
        self.clock_drift = (self.clock_drift + error_ms * drift_gain).clamp(0.0, MAX_RATE_INCREASE);
        let target =
            1.0 + (self.clock_drift + error_ms * QUEUE_RATE_GAIN).clamp(0.0, MAX_RATE_INCREASE);
        (target != self.ratio && (target == 1.0 || (target - self.ratio).abs() >= 0.0005))
            .then_some(target)
    }
}

// The decoder and device are exclusively owned by Playback and all callbacks
// take the same lock. SDL's audio stream functions support cross-thread calls.
unsafe impl Send for Playback {}

impl Drop for Playback {
    fn drop(&mut self) {
        unsafe {
            opus_multistream_decoder_destroy(self.decoder.as_ptr());
        }
    }
}

#[derive(Clone, Copy, Default)]
pub struct AudioStats {
    pub queued: u64,
    pub overrun: u64,
    pub errors: u64,
    pub concealed: u64,
    pub stream_channels: u32,
    pub device_channels: Option<u32>,
    pub peak_queue_ms: u32,
    pub device_buffer_ms: Option<u32>,
    pub max_packet_gap_ms: u32,
    pub burst_overruns: u64,
    pub udp_gap_ms: u32,
    pub decode_wait_ms: u32,
    pub pending_discarded: u64,
}

struct AudioState {
    playback: Option<Playback>,
    stats: AudioStats,
    volume: u8,
}

static AUDIO: Mutex<AudioState> = Mutex::new(AudioState {
    playback: None,
    volume: 100,
    stats: AudioStats {
        queued: 0,
        overrun: 0,
        errors: 0,
        concealed: 0,
        stream_channels: 0,
        device_channels: None,
        peak_queue_ms: 0,
        device_buffer_ms: None,
        max_packet_gap_ms: 0,
        burst_overruns: 0,
        udp_gap_ms: 0,
        decode_wait_ms: 0,
        pending_discarded: 0,
    },
});

pub fn stats() -> AudioStats {
    let mut stats = AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .stats;
    let delivery = crate::audio_stream::delivery_stats();
    stats.udp_gap_ms = delivery.udp_gap_ms;
    stats.decode_wait_ms = delivery.decode_wait_ms;
    stats.pending_discarded = delivery.pending_discarded;
    stats
}

pub(super) fn start_volume(percent: u8) {
    AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .volume = percent.min(100);
}

#[cfg(feature = "windows-viewer")]
pub fn set_volume(percent: u8) -> Result<(), String> {
    let percent = percent.min(100);
    let mut state = AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let AudioState {
        playback,
        stats,
        volume,
    } = &mut *state;
    if let Some(playback) = playback {
        if let Some(output) = &playback.output {
            let stream = output.as_ptr();
            if !unsafe { SDL_SetAudioStreamGain(stream, f32::from(percent) / 100.0) } {
                return Err(sdl_error());
            }
            if percent == 0 {
                unsafe { SDL_ClearAudioStream(stream) };
            }
        } else if percent > 0 {
            let output = Output::open(stats.stream_channels as c_int, percent)?;
            playback.queue_rate = QueueRate::new(output.period_ms);
            stats.device_channels = output.channels;
            stats.device_buffer_ms = output.period_ms.map(|period| period as u32);
            playback.output = Some(output);
        }
    }
    *volume = percent;
    Ok(())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_start(
    rate: c_int,
    channels: c_int,
    streams: c_int,
    coupled: c_int,
    samples_per_frame: c_int,
    mapping: *const u8,
) -> c_int {
    if rate != SAMPLE_RATE
        || AudioLayout::from_channels(channels).is_none()
        || !(1..=channels).contains(&streams)
        || !(0..=streams).contains(&coupled)
        || streams + coupled != channels
        || !(120..=2880).contains(&samples_per_frame)
        || mapping.is_null()
    {
        eprintln!("Beam: unsupported Opus configuration");
        return -1;
    }
    let mut state = AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    if state.playback.is_some() {
        return -1;
    }
    state.stats = AudioStats::default();
    let mut error = 0;
    let decoder = unsafe {
        opus_multistream_decoder_create(rate, channels, streams, coupled, mapping, &mut error)
    };
    let Some(decoder) = NonNull::new(decoder) else {
        eprintln!("Beam: could not initialize Opus ({error})");
        return -1;
    };
    let output = match (state.volume > 0)
        .then(|| Output::open(channels, state.volume))
        .transpose()
    {
        Ok(opened) => opened,
        Err(message) => {
            unsafe { opus_multistream_decoder_destroy(decoder.as_ptr()) };
            eprintln!("Beam: could not open the playback device ({message})");
            return -1;
        }
    };
    let period = output.as_ref().and_then(|output| output.period_ms);
    let queue_rate = QueueRate::new(period);
    state.stats.stream_channels = channels as u32;
    state.stats.device_channels = output.as_ref().and_then(|output| output.channels);
    state.stats.device_buffer_ms = period.map(|period| period as u32);
    state.playback = Some(Playback {
        decoder,
        output,
        samples_per_frame,
        frame_bytes: channels * size_of::<i16>() as c_int,
        pcm: vec![0; (samples_per_frame * channels) as usize],
        queue_rate,
        last_packet: None,
    });
    0
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_packet(data: *const u8, bytes: c_int) {
    let mut state = AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let AudioState {
        playback,
        stats,
        volume,
    } = &mut *state;
    let Some(playback) = playback else {
        return;
    };
    let now = Instant::now();
    let gap = playback.last_packet.replace(now).map(|last| now - last);
    if let Some(gap) = gap {
        stats.max_packet_gap_ms = stats
            .max_packet_gap_ms
            .max(gap.as_millis().min(u128::from(u32::MAX)) as u32);
    }
    let samples = unsafe {
        opus_multistream_decode(
            playback.decoder.as_ptr(),
            data,
            bytes,
            playback.pcm.as_mut_ptr(),
            playback.samples_per_frame,
            0,
        )
    };
    if samples <= 0 {
        stats.errors += 1;
        return;
    }
    if data.is_null() {
        stats.concealed += 1;
    }
    let Some(output) = playback.output.as_ref().filter(|_| *volume > 0) else {
        return;
    };
    let count = samples * playback.frame_bytes;
    let output = output.as_ptr();
    let queued = unsafe { SDL_GetAudioStreamQueued(output) };
    if queued < 0 {
        stats.errors += 1;
        return;
    }
    let queued_frames = queued / playback.frame_bytes;
    if let Some(ratio) = playback.queue_rate.observe(queued_frames, samples) {
        if unsafe { SDL_SetAudioStreamFrequencyRatio(output, ratio) } {
            playback.queue_rate.ratio = ratio;
        } else {
            stats.errors += 1;
        }
    }
    if queued_frames > (MAX_QUEUE_FRAMES - samples).max(0) {
        // Keep Opus history current while bounding the amount of waiting PCM.
        stats.overrun += 1;
        let half_block_us = playback.samples_per_frame as u128 * 500_000 / SAMPLE_RATE as u128;
        if gap.is_some_and(|gap| gap.as_micros() < half_block_us) {
            stats.burst_overruns += 1;
        }
    } else if unsafe { SDL_PutAudioStreamData(output, playback.pcm.as_ptr().cast(), count) } {
        stats.queued += 1;
        let depth_ms = (queued_frames + samples) / FRAMES_PER_MS;
        stats.peak_queue_ms = stats.peak_queue_ms.max(depth_ms as u32);
    } else {
        stats.errors += 1;
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_audio_stop() {
    let playback = AUDIO
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .playback
        .take();
    drop(playback);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn queue_rate_ignores_brief_bursts_and_recovers_from_sustained_growth() {
        let mut rate = QueueRate::new(Some(10.0));
        for packet in 0..20 {
            // A 20 ms burst in one measurement window, followed by normal depth.
            let depth = if packet < 4 { 48 } else { 10 };
            assert_eq!(rate.observe(depth * FRAMES_PER_MS, 240), None);
        }
        for _ in 0..200 {
            if let Some(ratio) = rate.observe(48 * FRAMES_PER_MS, 240) {
                rate.ratio = ratio;
            }
        }
        assert!(rate.ratio > 1.005 && rate.ratio <= 1.0 + MAX_RATE_INCREASE);
        for _ in 0..200 {
            if let Some(ratio) = rate.observe(10 * FRAMES_PER_MS, 240) {
                rate.ratio = ratio;
            }
        }
        assert_eq!(rate.ratio, 1.0);
    }

    #[test]
    fn audio_clock_correction_prevents_overruns_with_slow_playback_clock() {
        fn simulate(adjust: bool) -> usize {
            let mut rate = QueueRate::new(Some(10.0));
            let mut queued_frames = 0.0f64;
            let mut overruns = 0;
            for _ in 0..24_000 {
                // One 5 ms packet arrives while the device consumes 238 of 240 frames.
                queued_frames = (queued_frames - 238.0 * f64::from(rate.ratio)).max(0.0);
                if adjust {
                    if let Some(ratio) = rate.observe(queued_frames as c_int, 240) {
                        rate.ratio = ratio;
                    }
                }
                if queued_frames + 240.0 <= f64::from(MAX_QUEUE_FRAMES) {
                    queued_frames += 240.0;
                } else {
                    overruns += 1;
                }
            }
            overruns
        }

        assert!(simulate(false) > 50);
        assert_eq!(simulate(true), 0);
    }

    #[test]
    fn preserves_queue_headroom_with_batched_device_reads_and_packet_arrivals() {
        let device_frames = 1024.0;
        let device_ms = device_frames * 1000.0 / f64::from(SAMPLE_RATE);
        for (clock_scale, delayed_packets, initial_read_ms, allowed_overruns) in [
            (0.995, 4, 0.0, 0),
            (0.9885, 3, 0.0, 2),
            (0.9885, 3, device_ms / 2.0, 2),
        ] {
            let mut rate = QueueRate::new(Some(device_ms as f32));
            let mut next_read_ms = initial_read_ms;
            let mut queued_frames = 0.0f64;
            let mut overruns = 0;
            for packet in 0..60_000 {
                let mut arrival_ms = f64::from(packet) * 5.0;
                let phase = packet % 257;
                if packet > 100 && (1..=delayed_packets).contains(&phase) {
                    // Delay a few packets until the following packet arrives.
                    arrival_ms += f64::from((delayed_packets + 1 - phase) * 5);
                }
                while next_read_ms <= arrival_ms {
                    queued_frames =
                        (queued_frames - device_frames * f64::from(rate.ratio)).max(0.0);
                    next_read_ms += device_ms / clock_scale;
                }
                if let Some(ratio) = rate.observe(queued_frames as c_int, 240) {
                    rate.ratio = ratio;
                }
                if queued_frames + 240.0 <= f64::from(MAX_QUEUE_FRAMES) {
                    queued_frames += 240.0;
                } else {
                    overruns += 1;
                }
            }
            assert!(
                overruns <= allowed_overruns,
                "{overruns} at {clock_scale}, first read at {initial_read_ms}"
            );
        }
    }
}
