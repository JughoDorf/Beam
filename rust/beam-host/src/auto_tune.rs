use std::sync::OnceLock;

#[repr(C)]
#[derive(Clone, Copy)]
struct Cpu {
    logical: u32,
    physical: u32,
}

impl Cpu {
    fn software_fps(self, width: i32, height: i32) -> i32 {
        let pixels = i64::from(width.max(1)) * i64::from(height.max(1));
        // SMT siblings share execution resources. Use the existing logical-thread
        // tiers only when the OS can't report the process's core topology.
        let fast = if self.physical > 0 {
            self.physical >= 8
        } else {
            self.logical >= 12
        };
        let moderate = if self.physical > 0 {
            self.physical >= 4
        } else {
            self.logical >= 6
        };
        if pixels <= 1280 * 720 && fast {
            60
        } else if pixels <= 1280 * 720 && moderate {
            45
        } else if pixels <= 1920 * 1080 && moderate {
            30
        } else {
            24
        }
    }
}

fn host_cpu() -> Cpu {
    static CPU: OnceLock<Cpu> = OnceLock::new();
    *CPU.get_or_init(|| {
        let logical = std::thread::available_parallelism()
            .ok()
            .and_then(|count| u32::try_from(count.get()).ok())
            .unwrap_or(1);
        #[cfg(windows)]
        let physical = physical_cores().min(logical);
        #[cfg(not(windows))]
        let physical = 0;
        Cpu { logical, physical }
    })
}

#[cfg(windows)]
fn physical_cores() -> u32 {
    use std::{mem::size_of, ptr::null_mut};
    use windows_sys::Win32::System::{
        SystemInformation::{
            GetLogicalProcessorInformation, RelationProcessorCore,
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION,
        },
        Threading::{GetActiveProcessorGroupCount, GetCurrentProcess, GetProcessAffinityMask},
    };

    // This fixed-width API reports a single processor group. In a multi-group
    // system use the OS parallelism estimate instead of counting a partial set.
    let (mut process_mask, mut system_mask) = (0, 0);
    if unsafe { GetActiveProcessorGroupCount() } != 1
        || unsafe {
            GetProcessAffinityMask(GetCurrentProcess(), &mut process_mask, &mut system_mask)
        } == 0
    {
        return 0;
    }

    let mut bytes = 0;
    unsafe { GetLogicalProcessorInformation(null_mut(), &mut bytes) };
    let record_size = size_of::<SYSTEM_LOGICAL_PROCESSOR_INFORMATION>();
    let length = bytes as usize;
    if length == 0 || !length.is_multiple_of(record_size) {
        return 0;
    }
    let mut records = vec![SYSTEM_LOGICAL_PROCESSOR_INFORMATION::default(); length / record_size];
    if unsafe { GetLogicalProcessorInformation(records.as_mut_ptr(), &mut bytes) } == 0
        || bytes as usize > length
        || !(bytes as usize).is_multiple_of(record_size)
    {
        return 0;
    }
    records[..bytes as usize / record_size]
        .iter()
        .filter(|core| {
            core.Relationship == RelationProcessorCore && core.ProcessorMask & process_mask != 0
        })
        .count() as u32
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub(super) struct Profile {
    width: i32,
    height: i32,
    fps: i32,
    budget_kbps: i32,
}

impl Profile {
    fn new(height: i32, fps: i32, budget_kbps: i32) -> Self {
        let width = match height {
            1080 => 1920,
            720 => 1280,
            540 => 960,
            _ => 640,
        };
        Self {
            width,
            height,
            fps,
            budget_kbps,
        }
    }

    pub(super) fn wire(self) -> String {
        let Self {
            width,
            height,
            fps,
            budget_kbps,
        } = self;
        // Keep the advertised request in the client's range. RTSP still clamps
        // the total budget if the administrator set a limit below 1 Mbit/s.
        format!("{width}x{height}x{fps}x{}", budget_kbps.max(1_000))
    }
}

#[repr(C)]
pub(super) struct Profiles {
    cpu: Cpu,
    software_fps_720p: i32,
    software_fps_1080p: i32,
    pub(super) balanced: Profile,
    pub(super) weak_link: Profile,
}

impl Profiles {
    pub(super) fn weak_link_start_kbps(&self) -> Option<i32> {
        const START_KBPS: i32 = 1_200;
        (self.weak_link.budget_kbps > START_KBPS).then_some(START_KBPS)
    }
}

fn profiles(cpu: Cpu, software: bool, max_kbps: i32) -> Profiles {
    let software_fps_720p = cpu.software_fps(1280, 720);
    let software_fps_1080p = cpu.software_fps(1920, 1080);
    let fps_720p = if software { software_fps_720p } else { 60 };
    // Total session budget including FEC, audio and protocol overhead.
    // These are starting points rather than measured link capacity.
    let weak_link = if max_kbps <= 0 || max_kbps >= 4_000 {
        Profile::new(720, fps_720p.min(30), 4_000)
    } else if max_kbps >= 2_000 {
        Profile::new(540, fps_720p.min(30), max_kbps.min(3_000))
    } else {
        Profile::new(360, fps_720p.min(30), max_kbps.min(1_000))
    };
    let balanced = if max_kbps > 0 && max_kbps < 5_000 {
        weak_link
    } else if (1..10_000).contains(&max_kbps) {
        Profile::new(720, fps_720p.min(30), max_kbps.min(5_000))
    } else if software && software_fps_1080p < 30 {
        Profile::new(720, fps_720p, 4_000)
    } else {
        let (fps, budget) = if software { (30, 10_000) } else { (60, 20_000) };
        Profile::new(
            1080,
            fps,
            if max_kbps > 0 {
                max_kbps.min(budget)
            } else {
                budget
            },
        )
    };
    Profiles {
        cpu,
        software_fps_720p,
        software_fps_1080p,
        balanced,
        weak_link,
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_auto_tune_profiles(software: bool, max_kbps: i32) -> Profiles {
    host_profiles(software, max_kbps)
}

pub(super) fn host_profiles(software: bool, max_kbps: i32) -> Profiles {
    profiles(host_cpu(), software, max_kbps)
}

#[unsafe(no_mangle)]
extern "C" fn beam_auto_tune_software_fps(width: i32, height: i32) -> i32 {
    host_cpu().software_fps(width, height)
}

#[repr(C)]
#[derive(Clone, Copy)]
struct SmokeSample {
    backend: u32,
    codec: u32,
    frames: u32,
    worst_us: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Selection {
    backend: u32,
    preferred_codec: u32,
    codec_mask: u32,
    bitrate_kbps: i32,
}

const SOFTWARE: u32 = 4;
const READY_FRAMES: u32 = 6;

fn select(samples: &[SmokeSample], display_hz: u32, limit_kbps: i32) -> Selection {
    let works = |sample: &&SmokeSample| {
        (1..=SOFTWARE).contains(&sample.backend)
            && sample.codec < 3
            && sample.frames >= READY_FRAMES
            && sample.worst_us != 0
            && sample.worst_us
                <= if sample.backend == SOFTWARE {
                    66_667
                } else {
                    33_333
                }
    };
    // H.264 is a prerequisite so older Moonlight and Beam clients still connect.
    let Some(h264) = samples
        .iter()
        .filter(works)
        .filter(|sample| sample.codec == 0)
        .min_by_key(|sample| (sample.backend == SOFTWARE, sample.worst_us))
    else {
        return Selection::default();
    };
    let mut codec_mask = 0;
    let mut preferred_codec = 0;
    for sample in samples
        .iter()
        .filter(works)
        .filter(|sample| sample.backend == h264.backend)
    {
        codec_mask |= 1 << sample.codec;
        // A more efficient codec is preferred only within the tested frame budget.
        // On CPU keep H.264: high-load software codecs have less headroom in games.
        if h264.backend != SOFTWARE
            && sample.worst_us <= (h264.worst_us * 2).max(4_000)
            && sample.worst_us <= 12_500
        {
            preferred_codec = preferred_codec.max(sample.codec);
        }
    }
    let budget = if h264.backend == SOFTWARE {
        16_000
    } else {
        match display_hz {
            0..=60 => 35_000,
            61..=100 => 45_000,
            _ => 60_000,
        }
    };
    Selection {
        backend: h264.backend,
        preferred_codec,
        codec_mask,
        bitrate_kbps: if limit_kbps > 0 {
            limit_kbps.min(budget)
        } else {
            budget
        },
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_auto_tune_select(
    samples: *const SmokeSample,
    count: usize,
    display_hz: u32,
    limit_kbps: i32,
) -> Selection {
    if samples.is_null() || count == 0 || count > 12 {
        return Selection::default();
    }
    select(
        unsafe { std::slice::from_raw_parts(samples, count) },
        display_hz,
        limit_kbps,
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefers_stable_hardware_and_respects_the_configured_network_ceiling() {
        let sample = |backend, codec, frames, worst_us| SmokeSample {
            backend,
            codec,
            frames,
            worst_us,
        };
        let samples = [
            sample(1, 0, 5, 800), // NVIDIA probe never finished.
            sample(2, 0, 6, 2_500),
            sample(2, 1, 6, 4_100),
            sample(2, 2, 6, 16_000), // Too slow to prefer over H.264.
            sample(3, 1, 6, 800),    // Missing the mandatory compatibility codec.
            sample(SOFTWARE, 0, 6, 1_000),
        ];
        assert_eq!(
            select(&samples, 144, 9_000),
            Selection {
                backend: 2,
                preferred_codec: 1,
                codec_mask: 7,
                bitrate_kbps: 9_000
            }
        );
        assert_eq!(select(&samples[..1], 60, 0), Selection::default());
        assert_eq!(select(&samples[5..], 60, 0).backend, SOFTWARE);
    }

    #[test]
    fn physical_cores_change_only_the_software_profile() {
        let cpu = |physical| Cpu {
            logical: 12,
            physical,
        };
        assert_eq!(cpu(8).software_fps(1280, 720), 60);
        assert_eq!(cpu(6).software_fps(1280, 720), 45);
        assert_eq!(cpu(6).software_fps(1920, 1080), 30);
        assert_eq!(cpu(6).software_fps(3840, 2160), 24);
        assert_eq!(cpu(2).software_fps(1280, 720), 24);
        assert_eq!(cpu(0).software_fps(1280, 720), 60);
        assert_eq!(
            profiles(cpu(2), false, 0).balanced,
            Profile::new(1080, 60, 20_000)
        );
        assert_eq!(
            profiles(cpu(2), true, 0).balanced,
            Profile::new(720, 24, 4_000)
        );
    }

    #[test]
    fn recommendations_fit_explicit_total_bandwidth_limits() {
        let cpu = Cpu {
            logical: 12,
            physical: 6,
        };
        let default = profiles(cpu, false, 0);
        assert_eq!(default.weak_link, Profile::new(720, 30, 4_000));
        let limited = profiles(cpu, false, 3_000);
        assert_eq!(limited.balanced, Profile::new(540, 30, 3_000));
        assert_eq!(limited.balanced, limited.weak_link);
        let very_limited = profiles(cpu, true, 900);
        assert_eq!(very_limited.weak_link, Profile::new(360, 30, 900));
    }
}
