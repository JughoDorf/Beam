use std::{
    collections::BTreeMap,
    env, fs,
    io::{self, Read},
    os::windows::process::CommandExt,
    process::{Child, Command, Stdio},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
        mpsc::{self, Receiver, SyncSender, TryRecvError},
    },
    thread,
    time::{Duration, Instant},
};

use beam_media::viewer::{
    Brush, DesktopPoint, DrawingCommand, OverlaySettings, PREVIEW_BYTES, PreviewAction, SessionUi,
    SessionWake,
};
use beam_protocol::{MAX_STATUS_BYTES, Result, applist::App, read_status};
use tokio::time::timeout;

use crate::{ProfileSource, VerifiedHost, connect_paired, request_xml};
use serde::{Deserialize, Serialize};

mod clipboard;
mod drawing;
pub mod network;
mod switching;
use switching::{Screen, Switches};

const CREATE_NO_WINDOW: u32 = 0x0800_0000;
const SWITCH_TIMEOUT: Duration = Duration::from_secs(4);
const PREVIEW_RECONNECT_DELAY: Duration = Duration::from_secs(1);
const PREVIEW_RECONNECT_RESET: Duration = Duration::from_secs(30);

type SwitchReply = (Screen, Option<i32>, String);

fn wake_session(wake: &Mutex<Option<SessionWake>>) {
    let signal = wake
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .clone();
    if let Some(signal) = signal {
        signal.notify();
    }
}

#[derive(Default)]
struct PreviewFrames {
    latest: Option<Vec<u8>>,
    spare: Option<Vec<u8>>,
    first_frame: Option<Instant>,
}

struct Preview {
    number: u8,
    display: i32,
    child: Auxiliary,
    frames: Arc<Mutex<PreviewFrames>>,
    connection: PreviewConnection,
}

#[derive(PartialEq, Eq)]
enum PreviewConnection {
    Initial,
    Reconnecting,
    Recovered,
}

impl Preview {
    fn first_frame(&self) -> Option<Instant> {
        self.frames
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .first_frame
    }

    fn can_recover(&self, now: Instant) -> bool {
        self.first_frame().is_some_and(|first| {
            self.connection == PreviewConnection::Initial || now - first >= PREVIEW_RECONNECT_RESET
        })
    }
}

struct PreviewRecovery {
    number: u8,
    display: i32,
    due: Instant,
}

enum PreviewNext {
    Preview(Screen),
    Window(Screen, Option<DesktopPoint>),
}

struct Auxiliary {
    process: Child,
    errors: Arc<Mutex<Vec<u8>>>,
    readers: Vec<thread::JoinHandle<()>>,
}

impl Drop for Auxiliary {
    fn drop(&mut self) {
        drop(self.process.stdin.take());
        if !matches!(self.process.try_wait(), Ok(Some(_))) {
            let _ = self.process.kill();
            let _ = self.process.wait();
        }
        for reader in self.readers.drain(..) {
            let _ = reader.join();
        }
    }
}

impl Auxiliary {
    fn error(&self) -> Option<String> {
        let errors = self
            .errors
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        String::from_utf8_lossy(&errors)
            .lines()
            .rev()
            .find(|line| !line.trim().is_empty())
            .map(|line| line.chars().take(320).collect())
    }
}

pub struct Control<'a> {
    selector: &'a str,
    source: ProfileSource<'a>,
    channel: Option<String>,
    parent_gone: Option<Arc<AtomicBool>>,
    report_launch: bool,
    displays: BTreeMap<u8, i32>,
    display_labels: BTreeMap<u8, String>,
    adaptation: Option<network::Live>,
    open: BTreeMap<u8, Auxiliary>,
    switch: Option<SyncSender<Screen>>,
    replies: Receiver<SwitchReply>,
    switches: Switches,
    wake: Arc<Mutex<Option<SessionWake>>>,
    active_display: i32,
    preview: Option<Preview>,
    preview_recovery: Option<PreviewRecovery>,
    after_preview: Option<PreviewNext>,
    auto_preview: Option<u8>,
    drawing_route: Option<(hyper::http::uri::Authority, tokio_rustls::TlsConnector)>,
    drawing: Option<drawing::Transport>,
    clipboard: Option<clipboard::Sync>,
    hardware_decode: bool,
    preferred_codec: beam_media::VideoCodec,
}

impl<'a> Control<'a> {
    pub fn new(
        selector: &'a str,
        source: ProfileSource<'a>,
        host: VerifiedHost,
        displays: Vec<App>,
        current: i32,
        channel: Option<String>,
        parent_gone: Option<Arc<AtomicBool>>,
        auto_preview: Option<u8>,
        drawing_allowed: bool,
        clipboard_enabled: bool,
        hardware_decode: bool,
        preferred_codec: beam_media::VideoCodec,
    ) -> Self {
        let display_labels = displays
            .iter()
            .filter(|app| app.is_physical_display())
            .filter_map(|app| {
                let number = u8::try_from(app.number?).ok()?;
                let title = app.display_title();
                Some((
                    number,
                    if app.width != 0 && app.height != 0 {
                        format!("{title} · {} × {}", app.width, app.height)
                    } else {
                        title.to_owned()
                    },
                ))
            })
            .collect();
        let displays = displays
            .into_iter()
            .filter(|app| app.is_physical_display())
            .filter_map(|app| Some((u8::try_from(app.number?).ok()?, app.id)))
            .collect();
        let (switch, requests) = mpsc::sync_channel::<Screen>(1);
        let (send, replies) = mpsc::sync_channel(1);
        let wake = Arc::new(Mutex::new(None));
        let worker_wake = wake.clone();
        let worker_channel = channel.clone();
        let drawing_route = drawing_allowed.then(|| (host.route.clone(), host.connector.clone()));
        let clipboard = clipboard_enabled
            .then(|| clipboard::Sync::start(&host, channel.as_deref()))
            .and_then(|result| {
                result
                    .inspect_err(|error| {
                        eprintln!("Не удалось запустить синхронизацию буфера обмена: {error}");
                    })
                    .ok()
            });
        let switch = thread::Builder::new()
            .name("Beam display switch".into())
            .spawn(move || {
                let Ok(runtime) = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build()
                else {
                    return;
                };
                let mut active = Some(current);
                while let Ok(target) = requests.recv() {
                    let Screen { number, id } = target;
                    let result = if active == Some(id) {
                        Ok(())
                    } else {
                        runtime.block_on(switch_display(&host, id, worker_channel.as_deref()))
                    };
                    let text = match result {
                        Ok(()) => {
                            active = Some(id);
                            format!("Экран {number}")
                        }
                        Err(error) => {
                            active = None;
                            format!("Экран {number}: {error}")
                        }
                    };
                    if send.send((target, active, text)).is_err() {
                        break;
                    }
                    wake_session(&worker_wake);
                }
            })
            .ok()
            .map(|_| switch);
        Self {
            selector,
            source,
            channel,
            parent_gone,
            report_launch: false,
            displays,
            display_labels,
            adaptation: None,
            open: BTreeMap::new(),
            switch,
            replies,
            switches: Switches::default(),
            wake,
            active_display: current,
            preview: None,
            preview_recovery: None,
            after_preview: None,
            auto_preview,
            drawing_route,
            drawing: None,
            clipboard,
            hardware_decode,
            preferred_codec,
        }
    }

    pub fn report_launch(&mut self, enabled: bool) {
        self.report_launch = enabled;
    }

    pub fn set_adaptation(&mut self, adaptation: Option<network::Live>) {
        self.adaptation = adaptation;
    }

    pub fn stop_clipboard(&mut self) {
        self.clipboard.take();
    }

    fn open_window(&mut self, number: u8, id: i32, drop: Option<DesktopPoint>) -> Result<()> {
        if crate::launch_progress::exclusive_window() {
            return Err(io::Error::other("Для отдельного сеанса запустите ещё один Beam").into());
        }
        if self.open.contains_key(&number) {
            return Err(io::Error::other("Окно для этого экрана уже открыто").into());
        }
        let child = self.child(id, false, drop)?;
        self.open.insert(number, child);
        Ok(())
    }

    fn child(&self, id: i32, preview: bool, drop: Option<DesktopPoint>) -> Result<Auxiliary> {
        let channel = self
            .channel
            .as_deref()
            .filter(|_| self.parent_gone.is_none())
            .ok_or_else(|| {
                io::Error::other("Отдельное окно доступно из основного независимого сеанса")
            })?;
        let mut command = Command::new(env::current_exe()?);
        command.arg("view").arg(self.selector).arg(id.to_string());
        self.source.append_args(&mut command);
        command.args(["--parent-channel", channel]);
        if preview {
            command.arg("--pip-feed").stdout(Stdio::piped());
        } else {
            command
                .args(["--size", "960x540", "--fps", "30", "--bitrate", "4000"])
                .stdout(Stdio::null());
            if !self.hardware_decode {
                command.arg("--software-decoding");
            }
            if let Some(point) = drop {
                command
                    .arg("--window-drop")
                    .arg(format!("{},{}", point.x, point.y));
            }
            command.args(["--codec", self.preferred_codec.argument()]);
        }
        let mut process = command
            .stdin(Stdio::piped())
            .stderr(Stdio::piped())
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()?;
        let Some(mut stderr) = process.stderr.take() else {
            let _ = process.kill();
            let _ = process.wait();
            return Err(io::Error::other("Beam auxiliary stderr pipe unavailable").into());
        };
        let errors = Arc::new(Mutex::new(Vec::with_capacity(4096)));
        let received = errors.clone();
        let wake = self.wake.clone();
        let reader = thread::Builder::new()
            .name("Beam auxiliary stderr".into())
            .spawn(move || {
                let mut chunk = [0; 4096];
                while let Ok(count) = stderr.read(&mut chunk) {
                    if count == 0 {
                        break;
                    }
                    let mut output = received
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner);
                    let overflow = (output.len() + count).saturating_sub(chunk.len());
                    output.drain(..overflow);
                    output.extend_from_slice(&chunk[..count]);
                }
                wake_session(&wake);
            });
        let reader = reader.inspect_err(|_| {
            let _ = process.kill();
            let _ = process.wait();
        })?;
        Ok(Auxiliary {
            process,
            errors,
            readers: vec![reader],
        })
    }

    fn open_preview(&mut self, number: u8, id: i32, connection: PreviewConnection) -> Result<()> {
        let mut child = self.child(id, true, None)?;
        let Some(mut stream) = child.process.stdout.take() else {
            return Err(io::Error::other("BeamPiP frame pipe unavailable").into());
        };
        let frames = Arc::new(Mutex::new(PreviewFrames::default()));
        let sender = frames.clone();
        let wake = self.wake.clone();
        let reader = thread::Builder::new()
            .name("BeamPiP frames".into())
            .spawn(move || {
                let mut frame = vec![0; PREVIEW_BYTES];
                while stream.read_exact(&mut frame).is_ok() {
                    let mut slot = sender
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner);
                    slot.first_frame.get_or_insert_with(Instant::now);
                    let notify = slot.latest.is_none();
                    let old = slot.latest.replace(frame).or_else(|| slot.spare.take());
                    drop(slot);
                    if notify {
                        wake_session(&wake);
                    }
                    frame = old.unwrap_or_else(|| vec![0; PREVIEW_BYTES]);
                }
                wake_session(&wake);
            });
        child.readers.push(reader?);
        self.preview = Some(Preview {
            number,
            display: id,
            child,
            frames,
            connection,
        });
        Ok(())
    }

    fn replace_preview(&mut self, request: Option<PreviewNext>) -> Result<()> {
        self.preview_recovery = None;
        if let Some(preview) = &mut self.preview {
            drop(preview.child.process.stdin.take());
            self.after_preview = request;
            return Ok(());
        }
        match request {
            Some(PreviewNext::Preview(Screen { number, id })) => {
                self.open_preview(number, id, PreviewConnection::Initial)
            }
            Some(PreviewNext::Window(Screen { number, id }, drop)) => {
                self.open_window(number, id, drop)
            }
            None => Ok(()),
        }
    }

    fn preview_number(&self) -> Option<u8> {
        self.preview
            .as_ref()
            .map(|preview| preview.number)
            .or_else(|| {
                self.preview_recovery
                    .as_ref()
                    .map(|recovery| recovery.number)
            })
    }

    fn poll_preview(&mut self) -> Option<String> {
        if let Some(exit) = self
            .preview
            .as_mut()
            .and_then(|preview| preview.child.process.try_wait().ok().flatten())
        {
            let preview = self.preview.take()?;
            if preview.child.process.stdin.is_none() {
                if let Some(request) = self.after_preview.take() {
                    return self
                        .replace_preview(Some(request))
                        .err()
                        .map(|error| format!("BeamPiP: {error}"));
                }
                return None;
            }
            let reason = preview
                .child
                .error()
                .unwrap_or_else(|| "Поток миниатюры завершился".into());
            let now = Instant::now();
            eprintln!(
                "BeamPiP: экран {} завершился ({exit}): {reason}",
                preview.number
            );
            if !self.switches.swapping() && preview.can_recover(now) {
                self.preview_recovery = Some(PreviewRecovery {
                    number: preview.number,
                    display: preview.display,
                    due: now + PREVIEW_RECONNECT_DELAY,
                });
                return Some("BeamPiP: восстанавливаем соединение…".into());
            }
            return Some(format!("BeamPiP: {reason}"));
        }
        if !self.switches.swapping()
            && self
                .preview_recovery
                .as_ref()
                .is_some_and(|recovery| Instant::now() >= recovery.due)
        {
            let recovery = self.preview_recovery.take()?;
            if let Err(error) = self.open_preview(
                recovery.number,
                recovery.display,
                PreviewConnection::Reconnecting,
            ) {
                eprintln!("BeamPiP: повторное подключение не удалось: {error}");
                return Some(format!("BeamPiP: {error}"));
            }
            return Some(format!("BeamPiP: подключаем экран {}…", recovery.number));
        }
        if let Some(preview) = &mut self.preview
            && preview.child.process.stdin.is_some()
            && preview.connection == PreviewConnection::Reconnecting
            && preview.first_frame().is_some()
        {
            preview.connection = PreviewConnection::Recovered;
            return Some(format!("BeamPiP: экран {} восстановлен", preview.number));
        }
        None
    }

    fn select_screen(&mut self, target: Screen) -> bool {
        let sender = &self.switch;
        self.switches.select(target, |screen| {
            sender
                .as_ref()
                .is_some_and(|sender| sender.try_send(screen).is_ok())
        })
    }

    fn poll_switch(&mut self) -> Option<String> {
        let (target, active, message) = match self.replies.try_recv() {
            Ok(reply) => reply,
            Err(TryRecvError::Disconnected) if self.switches.pending() => {
                self.switches = Switches::default();
                return Some("Не удалось переключить экран".into());
            }
            Err(_) => return None,
        };
        let (previous, queued) = self.switches.finish(target)?;
        if let Some(active) = active {
            self.active_display = active;
            if let Some(screen) = previous
                && let Err(error) = self.replace_preview(Some(PreviewNext::Preview(screen)))
            {
                return Some(format!("BeamPiP: {error}"));
            }
        }
        if let Some(next) = queued {
            return Some(if self.select_screen(next) {
                format!("Переключаем на экран {}…", next.number)
            } else {
                "Не удалось переключить экран".into()
            });
        }
        Some(if active.is_some() {
            self.display_labels.get(&target.number).map_or_else(
                || format!("Смена монитора: {message}"),
                |label| format!("Смена монитора: {label}"),
            )
        } else {
            message
        })
    }
}

impl SessionUi for Control<'_> {
    fn clipboard_context(&mut self, enabled: bool, focused: bool) {
        if let Some(clipboard) = &mut self.clipboard {
            clipboard.context(enabled, focused);
        }
    }

    fn adaptation(&self) -> Option<beam_media::viewer::AdaptationStatus> {
        *self
            .adaptation
            .as_ref()?
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    fn clipboard_notice(&mut self) -> Option<bool> {
        self.clipboard.as_ref()?.notice()
    }

    fn select_display(&mut self, number: u8, separate_window: bool) -> Option<String> {
        if self.switches.swapping() {
            return Some("Переключаем экраны BeamPiP…".into());
        }
        let Some(&id) = self.displays.get(&number) else {
            return Some(format!("Экран {number} недоступен"));
        };
        if separate_window {
            return Some(match self.open_window(number, id, None) {
                Ok(()) => format!("Открываем экран {number} в отдельном окне…"),
                Err(error) => error.to_string(),
            });
        }
        Some(if self.select_screen(Screen { number, id }) {
            format!("Переключаем на экран {number}…")
        } else {
            "Не удалось переключить экран".into()
        })
    }

    fn poll(&mut self) -> Option<String> {
        if let Some(update) = self.poll_switch() {
            return Some(update);
        }
        let finished = self.open.iter_mut().find_map(|(&number, child)| {
            child
                .process
                .try_wait()
                .ok()
                .flatten()
                .map(|status| (number, status))
        });
        if let Some((number, status)) = finished {
            if let Some(child) = self.open.remove(&number) {
                if !status.success() {
                    let reason = child.error().unwrap_or_else(|| status.to_string());
                    return Some(format!("Отдельный экран {number}: {reason}"));
                }
            }
            return Some(format!("Окно экрана {number} закрыто"));
        }
        self.poll_preview()
    }

    fn set_wake(&mut self, wake: SessionWake) {
        *self
            .wake
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = Some(wake);
    }

    fn should_close(&self) -> bool {
        self.parent_gone
            .as_ref()
            .is_some_and(|flag| flag.load(Ordering::Acquire))
    }

    fn wait_for_video(&self) -> bool {
        self.parent_gone.is_some() || self.report_launch
    }

    fn overlay_enabled(&self) -> bool {
        self.parent_gone.is_none()
    }

    fn first_frame_presented(&mut self) {
        if self.report_launch {
            crate::launch_progress::report(crate::launch_progress::Stage::Ready);
        }
    }

    fn before_window_shown(&mut self) -> std::io::Result<()> {
        if self.report_launch {
            crate::launch_progress::before_show()?;
        }
        Ok(())
    }

    fn displays(&self) -> Vec<u8> {
        self.displays
            .keys()
            .copied()
            .filter(|number| *number <= 9)
            .collect()
    }

    fn independent(&self) -> bool {
        self.channel.is_some() && self.parent_gone.is_none()
    }

    fn allow_external_windows(&self) -> bool {
        !crate::launch_progress::exclusive_window()
    }

    fn preview(&mut self, action: PreviewAction) -> Option<String> {
        if !self.independent() {
            return Some("Сервер не поддерживает независимые окна BeamPiP".into());
        }
        if self.switches.swapping() && !matches!(action, PreviewAction::Close) {
            return None;
        }
        let result = match action {
            PreviewAction::Show(number) => {
                let chosen = if number == 0 {
                    self.displays
                        .iter()
                        .find(|(_, id)| **id != self.active_display)
                } else {
                    self.displays.get_key_value(&number)
                };
                let Some((&number, &id)) = chosen else {
                    return Some("Дополнительный экран недоступен".into());
                };
                if self.preview.as_ref().is_some_and(|preview| {
                    preview.number == number && preview.child.process.stdin.is_some()
                }) {
                    return None;
                }
                self.replace_preview(Some(PreviewNext::Preview(Screen { number, id })))
            }
            PreviewAction::Close => {
                self.switches.cancel_preview_swap();
                self.replace_preview(None)
            }
            PreviewAction::Detach(drop) => {
                if crate::launch_progress::exclusive_window() {
                    return Some("Для отдельного сеанса запустите ещё один Beam".into());
                }
                let number = self.preview_number()?;
                let id = *self.displays.get(&number)?;
                self.replace_preview(Some(PreviewNext::Window(Screen { number, id }, drop)))
            }
            PreviewAction::Swap => {
                let number = self.preview_number()?;
                let id = *self.displays.get(&number)?;
                if id == self.active_display {
                    return None;
                }
                let (&previous_number, _) = self
                    .displays
                    .iter()
                    .find(|(_, id)| **id == self.active_display)?;
                let Some(sender) = &self.switch else {
                    return Some("Не удалось переключить экраны BeamPiP".into());
                };
                let previous = Screen {
                    number: previous_number,
                    id: self.active_display,
                };
                if !self
                    .switches
                    .swap(Screen { number, id }, previous, |screen| {
                        sender.try_send(screen).is_ok()
                    })
                {
                    return Some("Дождитесь переключения экрана".into());
                }
                return Some("Переключаем экраны BeamPiP…".into());
            }
        };
        result.err().map(|error| format!("BeamPiP: {error}"))
    }

    fn preview_frame(&mut self, buffer: &mut Vec<u8>) -> (bool, bool) {
        let Some(preview) = &self.preview else {
            return (self.preview_recovery.is_some(), false);
        };
        if preview.child.process.stdin.is_none() {
            return (false, false);
        }
        let mut frames = preview
            .frames
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let Some(frame) = frames.latest.take() else {
            return (true, false);
        };
        let old = std::mem::replace(buffer, frame);
        if old.len() == PREVIEW_BYTES {
            frames.spare = Some(old);
        }
        (true, true)
    }

    fn start_preview(&mut self) -> Option<String> {
        let number = self.auto_preview.take()?;
        if number == 0 && self.displays.len() < 2 {
            return None;
        }
        self.preview(PreviewAction::Show(number))
    }

    fn save_overlay(&self, settings: OverlaySettings) {
        if let Err(error) = save_overlay(settings) {
            eprintln!("Не удалось сохранить оверлей Beam: {error}");
        }
    }

    fn drawing_allowed(&self) -> bool {
        self.drawing_route.is_some()
    }

    fn drawing(&mut self, command: DrawingCommand) -> bool {
        if let Some((route, connector)) = &self.drawing_route
            && self.drawing.is_none()
        {
            self.drawing = drawing::Transport::start(
                route.clone(),
                connector.clone(),
                self.channel.as_deref(),
                self.active_display,
            )
            .ok();
        }
        self.drawing
            .as_ref()
            .is_some_and(|transport| transport.send(command))
    }

    fn stop_drawing(&mut self) {
        self.drawing = None;
    }

    fn drawing_error(&mut self) -> Option<String> {
        self.drawing.as_mut().and_then(drawing::Transport::error)
    }
}

pub fn save_overlay(settings: OverlaySettings) -> Result<()> {
    write_overlay(active_overlay_path(), |_| settings)
}

pub const OVERLAY_PROFILE_ENV: &str = "BEAM_OVERLAY_PROFILE";

fn overlay_path(full_capture: bool) -> &'static str {
    if full_capture {
        "overlay-full-capture.json"
    } else {
        "overlay-desktop.json"
    }
}

fn active_overlay_path() -> &'static str {
    match env::var(OVERLAY_PROFILE_ENV).as_deref() {
        Ok("full-capture") => overlay_path(true),
        Ok("desktop") => overlay_path(false),
        _ => "overlay.json",
    }
}

#[cfg(feature = "native-ui")]
pub fn edit_profile_overlay(
    full_capture: bool,
    edit: impl FnOnce(&mut OverlaySettings),
) -> Result<()> {
    write_overlay(overlay_path(full_capture), |mut settings| {
        edit(&mut settings);
        settings
    })
}

fn write_overlay(
    name: &str,
    update: impl FnOnce(OverlaySettings) -> OverlaySettings,
) -> Result<()> {
    let root = crate::launcher::client_directory()?;
    fs::create_dir_all(&root)?;
    let lock = fs::OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(root.join("overlay.lock"))?;
    lock.lock()?;
    let temp = root.join(format!("overlay.{}.tmp", std::process::id()));
    let data = StoredOverlay::from(update(load_overlay_file(name)));
    fs::write(&temp, serde_json::to_vec(&data)?)?;
    let result = fs::rename(&temp, root.join(name));
    if result.is_err() {
        let _ = fs::remove_file(&temp);
    }
    Ok(result?)
}

#[derive(Deserialize, Serialize)]
#[serde(default)]
struct StoredOverlay {
    x: f32,
    y: f32,
    scale: u8,
    opacity: u8,
    classic_visible: bool,
    system_keys: Option<bool>,
    mode_toasts: bool,
    stretch: bool,
    brush_color: u32,
    brush_width: u8,
    brush_opacity: u8,
    brush_lifetime: u8,
    eraser: bool,
}

impl Default for StoredOverlay {
    fn default() -> Self {
        Self::from(OverlaySettings::default())
    }
}

impl From<OverlaySettings> for StoredOverlay {
    fn from(settings: OverlaySettings) -> Self {
        Self {
            x: settings.x,
            y: settings.y,
            scale: settings.scale,
            opacity: settings.opacity,
            classic_visible: settings.classic_visible,
            system_keys: settings.system_keys,
            mode_toasts: settings.mode_toasts,
            stretch: settings.stretch,
            brush_color: settings.brush.color,
            brush_width: settings.brush.width,
            brush_opacity: settings.brush.opacity,
            brush_lifetime: settings.brush.lifetime,
            eraser: settings.brush.eraser,
        }
    }
}

pub fn load_overlay() -> OverlaySettings {
    load_overlay_file(active_overlay_path())
}

#[cfg(feature = "native-ui")]
pub fn load_profile_overlay(full_capture: bool) -> OverlaySettings {
    load_overlay_file(overlay_path(full_capture))
}

fn load_overlay_file(name: &str) -> OverlaySettings {
    let stored = crate::launcher::client_directory()
        .ok()
        .and_then(|root| {
            fs::File::open(root.join(name))
                .or_else(|error| {
                    if name != "overlay.json" && error.kind() == io::ErrorKind::NotFound {
                        fs::File::open(root.join("overlay.json"))
                    } else {
                        Err(error)
                    }
                })
                .ok()
        })
        .and_then(|file| serde_json::from_reader::<_, StoredOverlay>(file.take(4096)).ok());
    stored.map_or_else(OverlaySettings::default, |s| OverlaySettings {
        x: s.x,
        y: s.y,
        scale: s.scale.clamp(75, 125),
        opacity: s.opacity.clamp(45, 100),
        classic_visible: s.classic_visible,
        system_keys: s.system_keys,
        mode_toasts: s.mode_toasts,
        stretch: s.stretch,
        brush: Brush {
            color: s.brush_color,
            width: s.brush_width,
            opacity: s.brush_opacity,
            lifetime: s.brush_lifetime,
            eraser: s.eraser,
        }
        .validated(),
    })
}

pub fn watch_parent() -> Arc<AtomicBool> {
    let stopped = Arc::new(AtomicBool::new(false));
    let signal = stopped.clone();
    thread::spawn(move || {
        let _ = io::stdin().lock().read_exact(&mut [0]);
        signal.store(true, Ordering::Release);
    });
    stopped
}

async fn switch_display(host: &VerifiedHost, id: i32, channel: Option<&str>) -> Result<()> {
    timeout(SWITCH_TIMEOUT, async {
        let (stream, _) = connect_paired(&host.route, &host.connector).await?;
        let mut path = format!("/beam/switch?uniqueid={}&appid={id}", &*host.client_id);
        if let Some(channel) = channel {
            path.push_str("&beamchannel=");
            path.push_str(channel);
        }
        let reply = request_xml(stream, &host.route, &path, MAX_STATUS_BYTES).await?;
        read_status(str::from_utf8(&reply)?)
    })
    .await?
}

#[cfg(test)]
mod overlay_preferences_tests {
    use super::*;

    #[test]
    fn older_profiles_enable_toasts_and_explicit_disable_round_trips() {
        let old: StoredOverlay = serde_json::from_str(r#"{"stretch":true,"scale":90}"#).unwrap();
        assert!(old.mode_toasts);
        assert!(old.stretch);
        let saved = StoredOverlay::from(OverlaySettings {
            mode_toasts: false,
            ..OverlaySettings::default()
        });
        let saved: StoredOverlay =
            serde_json::from_slice(&serde_json::to_vec(&saved).unwrap()).unwrap();
        assert!(!saved.mode_toasts);
    }
}
