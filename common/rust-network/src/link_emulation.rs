use super::*;
use latency::Histogram;

const FPS: i32 = 60;
const NOMINAL_KBPS: i32 = 12_000;
const FEC_CEILING: i32 = 20;
const PACKET_BYTES: i64 = 1200;

fn impairment(now_ms: u64, packet: i64) -> u32 {
    let tick = now_ms as u32;
    let mut value = 0xB34D_2026 ^ tick.wrapping_mul(0x9E37_79B9) ^ packet as u32;
    value ^= value >> 16;
    value = value.wrapping_mul(0x7FEB_352D);
    value ^= value >> 15;
    value = value.wrapping_mul(0x846C_A68B);
    value ^ (value >> 16)
}

#[derive(Default)]
struct Interval {
    received: i32,
    lost: i32,
    offered: i32,
    missing: i32,
    rtt: i64,
    min_rtt: i64,
    max_rtt: i64,
}

#[derive(Default, Debug)]
struct Outcome {
    first_cut_ms: Option<u64>,
    minimum_kbps: i32,
    final_kbps: i32,
    clean_fec_percent: i32,
    weak_fec_percent: i32,
    missing_packets: u32,
    lost_frames: u32,
    bottleneck_p95_ms: u16,
}

fn emulate(adaptive_path: bool) -> Outcome {
    let mut controller = NetworkController {
        bitrate: Controller::new(NOMINAL_KBPS, FPS, false),
        cadence: Cadence::new(FPS),
        protection: path::Protection::default(),
    };
    let mut result = Outcome::default();
    let mut congestion = Histogram::default();
    let mut report = Interval::default();
    let (mut fec, mut budget, mut limit) = (FEC_CEILING, NOMINAL_KBPS, 0);
    let mut tx_available_us = 0_i64;
    let mut next_frame_us = 0_i64;
    for now in (0..100_000_u64).step_by(1) {
        let link_weak = (12_000..42_000).contains(&now);
        let now_us = now as i64 * 1000;
        if now_us >= next_frame_us {
            let fps = if limit > 0 { limit } else { FPS };
            next_frame_us += 1_000_000 / i64::from(fps);
            let bitrate = i64::from(encoder_kbps(budget, fec, 128));
            let data = ((bitrate * 1000 / (8 * i64::from(fps))) + PACKET_BYTES - 1) / PACKET_BYTES;
            let parity = (data * i64::from(fec) + 99) / 100;
            let link_kbps = if link_weak { 4200 } else { 60_000 };
            let queue_limit_us = if link_weak { 85_000 } else { 12_000 };
            let service_us = PACKET_BYTES * 8 * 1000 / link_kbps;
            let mut lost_data = 0;
            let mut lost_parity = 0;
            for packet in 0..data + parity {
                let queued_us = tx_available_us.saturating_sub(now_us).max(0);
                let queue_drop = queued_us + service_us > queue_limit_us;
                let wire_drop = link_weak
                    && impairment(now, packet) % 100 < if now % 1700 < 200 { 8 } else { 2 };
                if !queue_drop {
                    tx_available_us = tx_available_us.max(now_us) + service_us;
                }
                if queue_drop || wire_drop {
                    if packet < data {
                        lost_data += 1
                    } else {
                        lost_parity += 1
                    }
                }
            }
            let wait_us = tx_available_us.saturating_sub(now_us).max(0);
            let jitter_ms = if link_weak {
                i64::from(impairment(now, -1) % 28)
            } else {
                0
            };
            let rtt = 8 + wait_us / 1000 + jitter_ms;
            let ok = lost_data <= parity - lost_parity;
            report.received += i32::from(ok);
            report.lost += i32::from(!ok);
            report.offered += data as i32;
            report.missing += lost_data as i32;
            report.rtt += rtt;
            report.min_rtt = if report.min_rtt == 0 {
                rtt
            } else {
                report.min_rtt.min(rtt)
            };
            report.max_rtt = report.max_rtt.max(rtt);
            if link_weak {
                congestion.record(wait_us as u64);
                result.missing_packets += lost_data as u32;
                result.lost_frames += u32::from(!ok);
            }
        }
        if now == 11_000 {
            result.clean_fec_percent = fec;
        }
        let interval_ms = if adaptive_path { 550 } else { 1000 };
        let frames = report.received + report.lost;
        if now == 0 || now % interval_ms != 0 || frames == 0 {
            continue;
        }
        if adaptive_path {
            fec = beam_net_controller_observe_path(
                &mut controller,
                (report.max_rtt - report.min_rtt) as i32,
                report.missing * 1000 / report.offered,
                FEC_CEILING,
                now,
            );
        }
        let target = beam_net_controller_feedback(
            &mut controller,
            Sample {
                rtt_ms: (report.rtt / i64::from(frames)) as i32,
                received_frames: report.received,
                lost_frames: report.lost,
                decode_us: 500,
                poor: 0,
            },
            now,
            0,
        );
        if link_weak {
            if target.budget_kbps < budget && result.first_cut_ms.is_none() {
                result.first_cut_ms = Some(now - 12_000);
            }
            result.weak_fec_percent = result.weak_fec_percent.max(fec);
            result.minimum_kbps = if result.minimum_kbps == 0 {
                target.budget_kbps
            } else {
                result.minimum_kbps.min(target.budget_kbps)
            };
        }
        (budget, limit) = (target.budget_kbps, target.limit_fps);
        report = Interval::default();
    }
    result.final_kbps = budget;
    result.bottleneck_p95_ms = congestion.p95().unwrap().ms;
    result
}

#[test]
fn stage2_link_emulation() {
    let before = emulate(false);
    let after = emulate(true);
    println!("Stage 1 policy: {before:?}\nStage 2 policy: {after:?}");
    assert!(after.first_cut_ms.unwrap() < before.first_cut_ms.unwrap());
    assert!(after.clean_fec_percent < before.clean_fec_percent);
    assert!(after.weak_fec_percent > after.clean_fec_percent);
    assert!(after.lost_frames < before.lost_frames);
    assert!(after.bottleneck_p95_ms <= before.bottleneck_p95_ms);
    assert!(after.final_kbps > after.minimum_kbps);
}
