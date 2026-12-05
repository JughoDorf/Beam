use std::{io, thread, time::Duration};

use beam_media::viewer::DrawingCommand;
use beam_protocol::{MAX_STATUS_BYTES, Result, read_drawing_epoch, read_status};
use http_body_util::{BodyExt, Full, Limited};
use hyper::{
    Method, Request, StatusCode, body::Bytes, client::conn::http1, header, http::uri::Authority,
};
use hyper_util::rt::TokioIo;
use serde_json::json;
use tokio::{
    sync::{mpsc, oneshot},
    time::timeout,
};
use tokio_rustls::TlsConnector;

use crate::connect_paired;

const TIMEOUT: Duration = Duration::from_millis(1500);
type Sender = http1::SendRequest<Full<Bytes>>;

pub(super) struct Transport {
    commands: mpsc::Sender<DrawingCommand>,
    error: oneshot::Receiver<String>,
    _stop: oneshot::Sender<()>,
}

impl Transport {
    pub fn start(
        route: Authority,
        connector: TlsConnector,
        channel: Option<&str>,
        app: i32,
    ) -> io::Result<Self> {
        let path = channel.map_or_else(
            || "/beam/drawing".into(),
            |channel| format!("/beam/drawing?beamchannel={channel}"),
        );
        let (commands, receive) = mpsc::channel(8);
        let (report, error) = oneshot::channel();
        let (stop, mut stopped) = oneshot::channel();
        thread::Builder::new()
            .name("Beam drawing".into())
            .spawn(move || {
                let result = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build();
                let result = match result {
                    Ok(runtime) => runtime.block_on(async {
                        tokio::select! {
                            biased;
                            _ = &mut stopped => Ok(()),
                            result = send_commands(route, connector, path, app, receive) => result,
                        }
                    }),
                    Err(error) => Err(error.into()),
                };
                if let Err(error) = result {
                    let _ = report.send(error.to_string());
                }
            })?;
        Ok(Self {
            commands,
            error,
            _stop: stop,
        })
    }

    pub fn send(&self, command: DrawingCommand) -> bool {
        self.commands.try_send(command).is_ok()
    }

    pub fn error(&mut self) -> Option<String> {
        self.error.try_recv().ok()
    }
}

async fn send_commands(
    route: Authority,
    connector: TlsConnector,
    path: String,
    app: i32,
    mut commands: mpsc::Receiver<DrawingCommand>,
) -> Result<()> {
    let mut connection = None;
    while let Some(command) = commands.recv().await {
        let mut active: Option<(Sender, String)> = connection.take();
        if active.as_ref().is_none_or(|(sender, _)| sender.is_closed()) {
            active = Some(
                timeout(TIMEOUT, async {
                    let (stream, _) = connect_paired(&route, &connector).await?;
                    let (mut sender, io) = http1::Builder::new()
                        .max_buf_size(16 * 1024)
                        .handshake(TokioIo::new(stream))
                        .await?;
                    tokio::spawn(async move {
                        let _ = io.await;
                    });
                    let response =
                        request(&mut sender, &route, &path, Method::GET, Bytes::new()).await?;
                    let epoch = read_drawing_epoch(str::from_utf8(&response)?)?;
                    Ok::<_, Box<dyn std::error::Error + Send + Sync>>((sender, epoch))
                })
                .await??,
            );
        }
        let (mut sender, epoch) = active.expect("drawing transport connected");
        let body = match command {
            DrawingCommand::Clear => json!({ "epoch": epoch, "clear": true }),
            DrawingCommand::Points {
                stroke,
                brush,
                points,
            } => json!({
                "epoch": epoch, "protocol": 2, "stroke": stroke.to_string(), "appid": app,
                "color": brush.color, "size": brush.width, "opacity": brush.opacity,
                "seconds": brush.lifetime, "tool": if brush.eraser { "eraser" } else { "pen" },
                "points": points,
            }),
        };
        let response = timeout(
            TIMEOUT,
            request(
                &mut sender,
                &route,
                &path,
                Method::POST,
                Bytes::from(serde_json::to_vec(&body)?),
            ),
        )
        .await??;
        read_status(str::from_utf8(&response)?)?;
        connection = Some((sender, epoch));
    }
    Ok(())
}

async fn request(
    sender: &mut Sender,
    route: &Authority,
    path: &str,
    method: Method,
    body: Bytes,
) -> Result<Bytes> {
    sender.ready().await?;
    let response = sender
        .send_request(
            Request::builder()
                .method(method)
                .uri(path)
                .header(header::HOST, route.as_str())
                .header(header::CONTENT_TYPE, "application/json")
                .body(Full::new(body))?,
        )
        .await?;
    if response.status() != StatusCode::OK {
        return Err(io::Error::other(format!("HTTP {}", response.status())).into());
    }
    Ok(Limited::new(response.into_body(), MAX_STATUS_BYTES)
        .collect()
        .await?
        .to_bytes())
}
