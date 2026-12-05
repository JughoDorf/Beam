use std::{
    io,
    sync::{Arc, Mutex},
    thread,
    time::{Duration, Instant},
};

use beam_media::{NetworkObservation, network_observation, viewer::AdaptationStatus};
use beam_protocol::{MAX_STATUS_BYTES, NetworkReply, Result};
use http_body_util::{BodyExt, Empty, Limited};
use hyper::{
    Request,
    body::Bytes,
    client::conn::http1::{self, SendRequest},
    header,
    http::uri::Authority,
};
use hyper_util::rt::TokioIo;
use tokio::{sync::oneshot, time};
use tokio_rustls::TlsConnector;

use crate::{VerifiedHost, connect_paired};

const REPORT_INTERVAL: Duration = Duration::from_secs(1);
const FAST_REPORT_INTERVAL: Duration = Duration::from_millis(550);
const REQUEST_TIMEOUT: Duration = Duration::from_secs(2);
const MAX_RECORDED_CHANGES: usize = 32;

type Sender = SendRequest<Empty<Bytes>>;

pub use beam_client_core::network::Report;
use beam_client_core::network::{AdaptationChange, QueueLatency, report_query};

pub(crate) type Live = Arc<Mutex<Option<AdaptationStatus>>>;

pub struct Feedback {
    live: Live,
    stop: Option<oneshot::Sender<()>>,
    worker: Option<thread::JoinHandle<Report>>,
}

impl Feedback {
    pub fn start(host: &VerifiedHost, channel: Option<&str>, trace: bool) -> io::Result<Self> {
        let (stop, cancelled) = oneshot::channel();
        let route = host.route.clone();
        let connector = host.connector.clone();
        let mut query = format!("/beam/network?uniqueid={}", &*host.client_id);
        if let Some(channel) = channel {
            query.push_str("&beamchannel=");
            query.push_str(channel);
        }
        let live = Live::default();
        let status = live.clone();
        let worker = thread::Builder::new()
            .name("Beam network feedback".into())
            .spawn(move || {
                let mut report = Report::default();
                if let Ok(runtime) = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build()
                {
                    runtime.block_on(async {
                        tokio::select! {
                            _ = cancelled => {}
                            _ = report_stream(route, connector, query, &mut report, &status, trace) => {}
                        }
                    });
                }
                report
            })?;
        Ok(Self {
            live,
            stop: Some(stop),
            worker: Some(worker),
        })
    }

    pub(crate) fn live(&self) -> Live {
        self.live.clone()
    }

    pub fn finish(mut self) -> Report {
        self.stop_and_join()
    }

    fn stop_and_join(&mut self) -> Report {
        // Cancel even a connection or request in flight before waiting on the thread.
        self.stop.take();
        self.worker
            .take()
            .and_then(|worker| worker.join().ok())
            .unwrap_or_default()
    }
}

impl Drop for Feedback {
    fn drop(&mut self) {
        self.stop_and_join();
    }
}

async fn report_stream(
    route: Authority,
    connector: TlsConnector,
    query: String,
    report: &mut Report,
    status: &Live,
    trace: bool,
) {
    let session_start = Instant::now();
    let mut connection = None;
    let mut epoch = String::new();
    let mut previous = NetworkObservation::default();
    let mut failures = 0_u32;
    let mut preparing = 0_u32;
    let mut interval = REPORT_INTERVAL;
    loop {
        let delay = interval * (1 << failures.saturating_sub(1).min(3));
        time::sleep(delay).await;
        let sample = network_observation();
        if sample.observed_at.is_none() {
            continue;
        }
        let update = report_query(sample, previous, &epoch, Instant::now());
        let path = format!("{query}&{}", update.as_deref().unwrap_or("hello=1"));
        let response = time::timeout(
            REQUEST_TIMEOUT,
            request(&mut connection, &route, &connector, &path),
        )
        .await;
        match response {
            Ok(Ok(reply)) if reply.code == 200 && reply.network_version == 1 => {
                failures = 0;
                if reply.network_ready == 0 {
                    epoch.clear();
                    preparing += 1;
                    if preparing >= 15 {
                        break;
                    }
                } else if reply.network_supported != 1 || !reply.valid_epoch() {
                    break;
                } else {
                    epoch = reply.network_epoch;
                    preparing = 0;
                    report.samples += u32::from(update.is_some());
                    report.active = reply.network_active == 1;
                    if report.budget_kbps > 0 && reply.network_budget_kbps > 0 {
                        report.budget_reductions +=
                            u32::from(reply.network_budget_kbps < report.budget_kbps);
                        report.budget_increases +=
                            u32::from(reply.network_budget_kbps > report.budget_kbps);
                        if reply.network_budget_kbps != report.budget_kbps
                            || reply.network_fps_limit != report.fps_limit
                            || reply.network_fec_percent != report.fec_percent
                        {
                            if report.changes.len() == MAX_RECORDED_CHANGES {
                                report.changes.pop_front();
                            }
                            report.changes.push_back(AdaptationChange {
                                at_ms: session_start.elapsed().as_millis() as u64,
                                budget_kbps: reply.network_budget_kbps,
                                target_kbps: reply.network_target_kbps,
                                applied_kbps: reply.network_video_kbps,
                                fps_limit: reply.network_fps_limit,
                                fec_percent: reply.network_fec_percent,
                                rtt_ms: sample.rtt_ms,
                                rtt_spread_ms: sample.rtt_spread_ms,
                                video_jitter_us: sample.video_jitter_us,
                            });
                        }
                    }
                    report.budget_kbps = reply.network_budget_kbps;
                    report.encoder_kbps = reply.network_video_kbps;
                    report.target_kbps = reply.network_target_kbps;
                    report.output_kbps = reply.network_encoder_output_kbps;
                    report.fps_limit = reply.network_fps_limit;
                    report.fec_percent = reply.network_fec_percent;
                    *status
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner) =
                        Some(AdaptationStatus {
                            active: report.active,
                            budget_kbps: report.budget_kbps,
                            fps_limit: report.fps_limit,
                            fec_percent: report.fec_percent,
                        });
                    report.stale_video_frames = reply.network_stale_video_frames;
                    report.host_input_queue =
                        reply
                            .network_host_input_queue_p95_ms
                            .map(|p95_ms| QueueLatency {
                                p95_ms,
                                samples: reply.network_host_input_queue_samples,
                                capped: reply.network_host_input_queue_capped == 1,
                            });
                    interval = if reply.network_policy_revision >= 22 {
                        FAST_REPORT_INTERVAL
                    } else {
                        REPORT_INTERVAL
                    };
                    if trace && update.is_some() {
                        println!(
                            "Beam network t_ms={} received={} lost={} rtt_ms={} decode_us={} poor={} budget_kbps={} encoder_kbps={} output_kbps={} fps_limit={}",
                            session_start.elapsed().as_millis(),
                            sample.received.saturating_sub(previous.received),
                            sample.lost.saturating_sub(previous.lost),
                            sample.rtt_ms,
                            sample.decode_us,
                            u8::from(sample.poor),
                            reply.network_budget_kbps,
                            reply.network_video_kbps,
                            reply.network_encoder_output_kbps,
                            reply.network_fps_limit,
                        );
                    }
                }
                previous = sample;
            }
            Ok(Ok(reply)) if matches!(reply.code, 400..=404 | 200) => break,
            Ok(Ok(reply)) if reply.code == 409 && update.is_none() => {
                preparing += 1;
                if preparing >= 15 {
                    break;
                }
            }
            _ => {
                failures = failures.saturating_add(1);
                // A lost response may have corresponded to a successful report.
                // Resynchronize rather than applying an interval twice.
                epoch.clear();
                connection = None;
                report.active = false;
            }
        }
    }
}

async fn request(
    connection: &mut Option<Sender>,
    route: &Authority,
    connector: &TlsConnector,
    path: &str,
) -> Result<NetworkReply> {
    if connection.as_ref().is_none_or(Sender::is_closed) {
        let (stream, _) = connect_paired(route, connector).await?;
        let (sender, io) = http1::Builder::new()
            .max_buf_size(16 * 1024)
            .handshake(TokioIo::new(stream))
            .await?;
        tokio::spawn(async move {
            let _ = io.await;
        });
        *connection = Some(sender);
    }
    let sender = connection
        .as_mut()
        .ok_or_else(|| io::Error::other("Beam feedback connection not initialized"))?;
    sender.ready().await?;
    let response = sender
        .send_request(
            Request::get(path)
                .header(header::HOST, route.as_str())
                .body(Empty::new())?,
        )
        .await?;
    if !response.status().is_success() {
        let code = response.status().as_u16();
        *connection = None;
        return Ok(NetworkReply {
            code,
            ..NetworkReply::default()
        });
    }
    let body = Limited::new(response.into_body(), MAX_STATUS_BYTES)
        .collect()
        .await?
        .to_bytes();
    NetworkReply::from_xml(std::str::from_utf8(&body)?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reports_only_fresh_new_wire_frames() {
        let now = Instant::now();
        let previous = NetworkObservation {
            received: 100,
            lost: 5,
            ..Default::default()
        };
        let sample = NetworkObservation {
            received: 156,
            lost: 9,
            observed_at: Some(now),
            decode_us: 380,
            rtt_ms: 23,
            rtt_spread_ms: 4,
            video_jitter_us: 6_200,
            poor: true,
            ..Default::default()
        };
        assert_eq!(
            report_query(sample, previous, "same-session", now).as_deref(),
            Some(
                "epoch=same-session&rtt=23&frames=56&lost=4&decode_us=380&poor=1&spread=7&packets=0&missing=0"
            ),
        );
        assert!(report_query(sample, sample, "same-session", now).is_none());
        assert!(report_query(sample, previous, "", now).is_none());
        assert!(
            report_query(
                sample,
                previous,
                "same-session",
                now + Duration::from_secs(3)
            )
            .is_none()
        );
    }
}
