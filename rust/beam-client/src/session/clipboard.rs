use std::{
    io,
    sync::{Arc, Mutex},
    thread::{self, JoinHandle},
};

use beam_client_core::clipboard::{LIMIT, REQUEST_TIMEOUT, clipboard_path, normalize, valid_text};
#[cfg(test)]
use hyper::header;
use hyper::http::uri::Authority;
use ring::digest::{SHA256, digest};
use tokio::sync::watch;
use tokio_rustls::TlsConnector;

use crate::{VerifiedHost, connect_paired, request_body};

mod win32;

type Hash = [u8; 32];

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Mode {
    #[default]
    Off,
    Foreground,
    Background,
}

#[derive(Clone)]
enum Action {
    Pull { sequence: u32 },
    Push(Arc<str>),
}

#[derive(Clone)]
struct Job {
    serial: u64,
    action: Action,
}

enum Reply {
    Written(Hash),
    Text { sequence: u32, text: String },
    Finished,
    Failed,
}

type Notice = Arc<Mutex<Option<bool>>>;
type Inbox = Arc<Mutex<Option<(u64, Reply)>>>;

#[derive(Default)]
struct Echo {
    incoming: Option<Hash>,
    last_sent: Option<Hash>,
}

impl Echo {
    fn should_send(&mut self, hash: Hash) -> bool {
        if self.incoming == Some(hash) {
            return false;
        }
        self.incoming = None;
        self.last_sent != Some(hash)
    }

    fn received(&mut self, hash: Hash) {
        self.incoming = Some(hash);
        self.last_sent = None;
    }
}

fn hash(text: &str) -> Hash {
    let mut result = [0; 32];
    result.copy_from_slice(digest(&SHA256, text.as_bytes()).as_ref());
    result
}

fn request(
    route: &Authority,
    path: &str,
    action: &Action,
) -> crate::Result<hyper::Request<http_body_util::Full<hyper::body::Bytes>>> {
    beam_client_core::clipboard::request(
        route,
        path,
        match action {
            Action::Pull { .. } => None,
            Action::Push(text) => Some(text),
        },
    )
}

async fn exchange(
    route: &Authority,
    connector: &TlsConnector,
    path: &str,
    action: &Action,
) -> crate::Result<Option<Reply>> {
    let (stream, _) = connect_paired(route, connector).await?;
    let request = request(route, path, action)?;
    let bytes = request_body(stream, request, LIMIT, true).await?;
    match action {
        Action::Pull { sequence } => {
            let text = normalize(std::str::from_utf8(&bytes)?);
            Ok(valid_text(&text).then_some(Reply::Text {
                sequence: *sequence,
                text,
            }))
        }
        Action::Push(text) => Ok(Some(Reply::Written(hash(text)))),
    }
}

pub(super) struct Sync {
    listener: Option<win32::Listener>,
    worker: Option<JoinHandle<()>>,
    mode: Mode,
    notice: Notice,
}

impl Sync {
    pub fn start(host: &VerifiedHost, channel: Option<&str>) -> io::Result<Self> {
        let path = clipboard_path(&host.client_id, channel);
        let route = host.route.clone();
        let connector = host.connector.clone();
        let (sender, mut jobs) = watch::channel::<Option<Job>>(None);
        let inbox = Inbox::default();
        let notice = Notice::default();
        let listener = win32::Listener::start(sender, inbox.clone(), notice.clone())?;
        let hwnd = listener.handle();
        let worker = thread::Builder::new().name("Beam clipboard HTTPS".into()).spawn(move || {
            let Ok(runtime) = tokio::runtime::Builder::new_current_thread().enable_all().build() else {
                return;
            };
            runtime.block_on(async {
                while jobs.changed().await.is_ok() {
                    loop {
                        let job = jobs.borrow_and_update().clone();
                        let Some(job) = job else { break };
                        tokio::select! {
                            biased;
                            changed = jobs.changed() => {
                                if changed.is_err() { return; }
                                continue;
                            }
                            response = tokio::time::timeout(REQUEST_TIMEOUT, exchange(&route, &connector, &path, &job.action)) => {
                                let reply = match response {
                                    Ok(Ok(reply)) => reply.unwrap_or(Reply::Finished),
                                    _ => Reply::Failed,
                                };
                                *inbox.lock().unwrap_or_else(std::sync::PoisonError::into_inner) =
                                    Some((job.serial, reply));
                                win32::notify_reply(hwnd);
                            }
                        }
                        break;
                    }
                }
            });
        })?;
        Ok(Self {
            listener: Some(listener),
            worker: Some(worker),
            mode: Mode::Off,
            notice,
        })
    }

    pub fn notice(&self) -> Option<bool> {
        self.notice
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .take()
    }

    pub fn context(&mut self, enabled: bool, focused: bool) {
        let mode = if !enabled {
            Mode::Off
        } else if focused {
            Mode::Foreground
        } else {
            Mode::Background
        };
        if mode != self.mode
            && let Some(listener) = &self.listener
        {
            self.mode = mode;
            listener.set_mode(mode);
        }
    }
}

impl Drop for Sync {
    fn drop(&mut self) {
        self.listener.take();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use http_body_util::BodyExt;
    use hyper::Method;

    use super::*;

    #[tokio::test]
    async fn paired_http_protocol_sends_raw_utf8_and_addresses_the_right_session() {
        let route = "127.0.0.1:47984".parse().unwrap();
        let path = clipboard_path("peer123", Some("room123"));
        assert_eq!(
            path,
            "/actions/clipboard?type=text&uniqueid=peer123&beamchannel=room123"
        );
        let body = "Буфер обмена\nПроверка";
        let post = request(&route, &path, &Action::Push(body.into())).unwrap();
        assert_eq!(post.method(), Method::POST);
        assert_eq!(post.uri().path_and_query().unwrap().as_str(), path);
        assert_eq!(
            post.headers()[header::CONTENT_TYPE],
            "text/plain; charset=utf-8"
        );
        assert_eq!(
            post.into_body().collect().await.unwrap().to_bytes(),
            body.as_bytes()
        );
        let get = request(&route, &path, &Action::Pull { sequence: 10 }).unwrap();
        assert_eq!(get.method(), Method::GET);
        assert!(
            get.into_body()
                .collect()
                .await
                .unwrap()
                .to_bytes()
                .is_empty()
        );
    }

    #[test]
    fn suppresses_echo_and_repeated_upload_with_normalized_line_endings() {
        let remote = hash("Привет\nBeam");
        let local = hash("Локальный текст");
        let mut echo = Echo::default();
        echo.received(remote);
        assert!(!echo.should_send(hash(&normalize("Привет\r\nBeam"))));
        assert!(echo.should_send(local));
        echo.last_sent = Some(local);
        assert!(!echo.should_send(local));
        assert!(echo.should_send(remote));
        assert!(!valid_text("bad\0text"));
    }

    #[test]
    fn legacy_session_path_omits_channel_for_hosts_without_independent_displays() {
        assert_eq!(
            clipboard_path("peer123", None),
            "/actions/clipboard?type=text&uniqueid=peer123"
        );
    }
}
