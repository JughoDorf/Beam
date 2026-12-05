/// Limit at the boundary where native encoders multiply kilobits by 1000
/// using a signed integer to get bits per second.
const MAX_ENCODER_KBPS: i32 = i32::MAX / 1_000;

#[repr(C)]
struct Request {
    announced_fps: i32,
    launch_fps_milli: i32,
    legacy_kbps: i32,
    configured_kbps: i32,
    max_kbps: i32,
    fec_percent: i32,
    audio_channels: i32,
    software_fps_cap: i32,
    recovery_kbps: i32,
    limit_framerate: bool,
    high_quality_audio: bool,
}

#[derive(Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Rate {
    fps: i32,
    encoder_fps_milli: i32,
    requested_kbps: i32,
    budget_kbps: i32,
    ceiling_kbps: i32,
    encoder_kbps: i32,
    audio_kbps: i32,
    warp_factor: i32,
}

fn calculate(request: &Request) -> Option<Rate> {
    if request.announced_fps < 0
        || request.legacy_kbps < 0
        || request.configured_kbps < 0
        || !(0..=8).contains(&request.audio_channels)
    {
        return None;
    }

    let announced = request.announced_fps;
    let announced_milli = match announced {
        0 => {
            if request.launch_fps_milli > 0 {
                request.launch_fps_milli
            } else {
                60_000
            }
        }
        1..=1_000 => announced * 1_000,
        _ => announced,
    };
    // Retain the negotiated frame-rate representation used by legacy sessions.
    let fps = if announced == 0 || announced > 4_000 {
        ((i64::from(announced_milli) + 500) / 1_000).max(1) as i32
    } else {
        announced
    };
    let mut encoder_fps_milli = if request.limit_framerate && request.launch_fps_milli > 0 {
        request.launch_fps_milli
    } else {
        announced_milli
    };
    let warp_factor = if request.limit_framerate && request.launch_fps_milli > 0 {
        let launch = i64::from(request.launch_fps_milli);
        ((i64::from(fps) * 1_000 + launch / 2) / launch).max(1) as i32
    } else {
        1
    };
    let fps = if request.software_fps_cap > 0 {
        encoder_fps_milli = encoder_fps_milli.min(request.software_fps_cap.saturating_mul(1_000));
        fps.min(request.software_fps_cap)
    } else {
        fps
    };
    let requested_kbps = if request.configured_kbps == 0 {
        request.legacy_kbps
    } else {
        request.configured_kbps
    };
    let ceiling = if request.max_kbps > 0 {
        request.max_kbps.min(MAX_ENCODER_KBPS)
    } else {
        MAX_ENCODER_KBPS
    };
    let budget_kbps =
        (i64::from(requested_kbps) * i64::from(warp_factor)).min(i64::from(ceiling)) as i32;
    let ceiling_kbps = if warp_factor == 1 && (1..=1_500).contains(&budget_kbps) {
        budget_kbps.max(request.recovery_kbps.clamp(0, 4_000).min(ceiling))
    } else {
        budget_kbps
    };
    let audio_kbps = request.audio_channels * if request.high_quality_audio { 256 } else { 96 };
    let encoder_kbps = if budget_kbps == 0 {
        0
    } else {
        beam_netcore::encoder_kbps(budget_kbps, request.fec_percent, audio_kbps)
    };
    Some(Rate {
        fps,
        encoder_fps_milli,
        requested_kbps,
        budget_kbps,
        ceiling_kbps,
        encoder_kbps,
        audio_kbps,
        warp_factor,
    })
}

#[unsafe(no_mangle)]
extern "C" fn beam_rtsp_rate(request: &Request, output: &mut Rate) -> bool {
    let Some(rate) = calculate(request) else {
        return false;
    };
    *output = rate;
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    fn request() -> Request {
        Request {
            announced_fps: 60,
            launch_fps_milli: 60_000,
            legacy_kbps: 7_200,
            configured_kbps: 9_000,
            max_kbps: 0,
            fec_percent: 20,
            audio_channels: 2,
            software_fps_cap: 0,
            recovery_kbps: 0,
            limit_framerate: true,
            high_quality_audio: false,
        }
    }

    #[test]
    fn retains_nominal_adjustments_and_uses_the_legacy_budget_when_needed() {
        let mut request = request();
        assert_eq!(calculate(&request).unwrap().encoder_kbps, 6_508);
        request.high_quality_audio = true;
        assert_eq!(calculate(&request).unwrap().encoder_kbps, 6_188);
        request.configured_kbps = 0;
        assert_eq!(calculate(&request).unwrap().budget_kbps, 7_200);
        request.max_kbps = 750;
        assert_eq!(calculate(&request).unwrap().encoder_kbps, 432);
    }

    #[test]
    fn recovery_preserves_the_initial_rate_and_the_server_limit() {
        let mut request = request();
        request.configured_kbps = 1_500;
        let fixed = calculate(&request).unwrap();
        request.recovery_kbps = 4_000;
        let recovery = calculate(&request).unwrap();
        assert_eq!(
            (recovery.budget_kbps, recovery.ceiling_kbps),
            (1_500, 4_000)
        );
        assert_eq!(recovery.encoder_kbps, fixed.encoder_kbps);
        request.max_kbps = 1_100;
        let capped = calculate(&request).unwrap();
        assert_eq!((capped.budget_kbps, capped.ceiling_kbps), (1_100, 1_100));
        request.max_kbps = 0;
        request.announced_fps = 120;
        let warp = calculate(&request).unwrap();
        assert_eq!(
            (warp.warp_factor, warp.budget_kbps, warp.ceiling_kbps),
            (2, 3_000, 3_000)
        );
    }

    #[test]
    fn handles_automatic_and_fractional_fps_without_dividing_by_zero() {
        let mut request = request();
        request.launch_fps_milli = 0;
        request.announced_fps = 59_940;
        let rate = calculate(&request).unwrap();
        assert_eq!(
            (rate.fps, rate.encoder_fps_milli, rate.warp_factor),
            (60, 59_940, 1)
        );
        request.announced_fps = 0;
        assert_eq!(calculate(&request).unwrap().encoder_fps_milli, 60_000);
        request.software_fps_cap = 30;
        let rate = calculate(&request).unwrap();
        assert_eq!((rate.fps, rate.encoder_fps_milli), (30, 30_000));
    }

    #[test]
    fn compensation_respects_the_host_limit_and_native_units() {
        let mut request = request();
        request.announced_fps = 240_000;
        request.max_kbps = 4_000;
        let rate = calculate(&request).unwrap();
        assert_eq!((rate.warp_factor, rate.budget_kbps), (4, 4_000));
        request.max_kbps = 0;
        assert_eq!(calculate(&request).unwrap().budget_kbps, 36_000);
        request.configured_kbps = i32::MAX;
        assert_eq!(calculate(&request).unwrap().budget_kbps, MAX_ENCODER_KBPS);
    }
}
