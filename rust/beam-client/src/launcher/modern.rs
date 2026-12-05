use std::{
    cell::RefCell,
    collections::HashSet,
    net::{IpAddr, SocketAddr},
    path::PathBuf,
    rc::Rc,
    sync::mpsc,
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

use slint::{ComponentHandle, Model, ModelRc, Timer, TimerMode, VecModel, Weak};
use windows_sys::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId};

use super::{
    Desktop, Error, Result, Source, Stage, Zeroizing, beam_connect, connection_runtime,
    fetch_screens,
    host_status::{self, Edit, INTERVAL, OFFLINE_GRACE},
    load_profiles, preferences, run_viewer_with,
};
use crate::{session, updates};

slint::include_modules!();

mod displays;
mod hosts;
mod previews;
mod settings;

#[derive(Clone)]
struct Row {
    view: Computer,
    source: Option<Source>,
    target: Option<beam_connect::Target>,
    missing: Option<Instant>,
    mac: Option<[u8; 6]>,
}

#[derive(Default)]
struct State {
    rows: Vec<Row>,
    model: Rc<VecModel<ComputerTile>>,
    previews: previews::Previews,
    auth: Option<Row>,
    preferences: Option<preferences::Settings>,
    editing: Option<Editing>,
    prepared: Option<Prepared>,
    account: Option<slint::SharedString>,
    poll: Option<tokio::sync::oneshot::Sender<()>>,
    discovery: Option<tokio::sync::oneshot::Sender<()>>,
    last_discovery: Option<Instant>,
    generation: u64,
    auth_cancel: Option<tokio::sync::oneshot::Sender<()>>,
    auth_generation: u64,
    session_position: Option<slint::PhysicalPosition>,
    release: Option<updates::Release>,
}

thread_local! {
    static STATE: RefCell<State> = RefCell::new(State::default());
}

pub fn run() -> Result<()> {
    super::detach_standalone_console();
    let window = BeamDesktop::new()?;
    let preferences = preferences::load().unwrap_or_default();
    sync_preferences(&window, preferences);
    window.set_computers(STATE.with_borrow(|state| ModelRc::from(state.model.clone())));
    window.set_version(env!("CARGO_PKG_VERSION").into());

    let weak = window.as_weak();
    window.on_refresh(move || {
        if let Some(window) = weak.upgrade() {
            STATE.with_borrow_mut(|state| state.previews.refresh(None));
            pause_polling();
            poll(&window, true);
        }
    });
    let weak = window.as_weak();
    window.on_filter(move || {
        if let Some(window) = weak.upgrade() {
            update_model(&window);
        }
    });
    let weak = window.as_weak();
    window.on_add(move || {
        if let Some(window) = weak.upgrade() {
            open_login(&window, None);
        }
    });
    let weak = window.as_weak();
    window.on_forget_computer(move |id| {
        if let Some(window) = weak.upgrade() {
            host_action(&window, id, HostAction::Forget);
        }
    });
    let weak = window.as_weak();
    window.on_wake_computer(move |id| {
        if let Some(window) = weak.upgrade()
            && let Some(mac) = lookup(&id).and_then(|row| row.mac)
        {
            match hosts::wake(mac) {
                Ok(()) => window.invoke_show_toast("Сигнал Wake-on-LAN отправлен".into(), false),
                Err(error) => window.invoke_show_toast(
                    format!("Не удалось отправить Wake-on-LAN. {error}").into(),
                    true,
                ),
            }
        }
    });
    let weak = window.as_weak();
    window.on_sign_out(move |id| {
        if let Some(window) = weak.upgrade() {
            host_action(&window, id, HostAction::SignOut);
        }
    });
    let weak = window.as_weak();
    window.on_select_computer(move |id| {
        let Some(window) = weak.upgrade() else { return };
        if let Some(row) = lookup(&id) {
            if row.view.ready || (row.target.is_some() && row.source.is_some()) {
                prepare_displays(&window, row);
            } else {
                open_login(&window, Some(row));
            }
        }
    });
    let weak = window.as_weak();
    window.on_leave_picker(move || {
        if let Some(window) = weak.upgrade() {
            release_picker(&window);
            if window.get_poll_enabled() {
                poll(&window, false);
            }
        }
    });
    let weak = window.as_weak();
    window.on_start_display(move |id| {
        if let Some(window) = weak.upgrade() {
            launch_display(&window, id);
        }
    });
    let weak = window.as_weak();
    window.on_change_user(move |id| {
        if let Some(window) = weak.upgrade()
            && let Some(row) = lookup(&id)
        {
            open_login(&window, Some(row));
        }
    });
    let weak = window.as_weak();
    window.on_sign_in(move |address, user, password, with_pin| {
        if let Some(window) = weak.upgrade() {
            sign_in(
                &window,
                address.trim().to_owned(),
                user.trim().to_owned(),
                Zeroizing::new(password.to_string()),
                with_pin,
            );
        }
    });
    let weak = window.as_weak();
    window.on_cancel_sign_in(move || {
        STATE.with_borrow_mut(|state| {
            state.auth_generation = state.auth_generation.wrapping_add(1);
            state.auth_cancel.take();
        });
        if let Some(window) = weak.upgrade() {
            window.set_busy(false);
            window.set_signing_in(false);
            window.set_login_secret("".into());
            window.set_pin_code("".into());
            poll(&window, false);
        }
    });
    let weak = window.as_weak();
    window.on_edit_settings(move |page| {
        if let Some(window) = weak.upgrade() {
            open_settings(&window, page);
        }
    });
    let weak = window.as_weak();
    window.on_cancel_settings(move || {
        if let Some(window) = weak.upgrade() {
            let prefs = STATE.with_borrow_mut(|state| {
                state.editing = None;
                state.preferences.unwrap_or_default()
            });
            let show_offline = window.get_show_offline();
            sync_preferences(&window, prefs);
            window.set_show_offline(show_offline);
            window.set_settings_open(false);
            if window.get_poll_enabled() {
                poll(&window, false);
            }
        }
    });
    let weak = window.as_weak();
    window.on_save_settings(move |next| {
        if let Some(window) = weak.upgrade()
            && let Some(changes) = STATE.with_borrow_mut(|state| {
                let editing = state.editing.as_mut()?;
                let index = usize::from(next.full_capture);
                editing.drafts[index] = next;
                Some(
                    editing
                        .original
                        .clone()
                        .into_iter()
                        .zip(editing.drafts.clone())
                        .collect(),
                )
            })
        {
            write_settings(&window, changes, None);
        }
    });
    let weak = window.as_weak();
    window.on_edit_profile(move |full_capture| {
        if let Some(window) = weak.upgrade() {
            let current = window.get_options();
            if let Some(next) = STATE.with_borrow_mut(|state| {
                let editing = state.editing.as_mut()?;
                let index = usize::from(current.full_capture);
                editing.drafts[index] = current;
                Some(editing.drafts[usize::from(full_capture)].clone())
            }) {
                window.global::<Theme>().set_swiss(!next.full_capture);
                window.set_options(next);
            }
        }
    });
    let weak = window.as_weak();
    window.on_quick_toggle(move |index| {
        if let Some(window) = weak.upgrade() {
            let was = window.get_options();
            let mut next = was.clone();
            match index {
                0 => next.view_only = !next.view_only,
                1 => next.fullscreen = !next.fullscreen,
                2 => next.pip = !next.pip,
                3 => next.audio = !next.audio,
                4 => next.stretch = !next.stretch,
                _ => return,
            }
            write_settings(&window, vec![(was, next)], None);
        }
    });
    let weak = window.as_weak();
    window.on_choose_mode(move |full_capture| {
        if let Some(window) = weak.upgrade()
            && window.get_options().full_capture != full_capture
        {
            write_settings(&window, Vec::new(), Some(full_capture));
        }
    });
    let weak = window.as_weak();
    window.on_choose_quality(move |index| {
        if let Some(window) = weak.upgrade() {
            quick_quality(&window, index);
        }
    });
    let weak = window.as_weak();
    window.on_check_updates(move || {
        if let Some(window) = weak.upgrade() {
            check_updates(&window, false);
        }
    });
    let weak = window.as_weak();
    window.on_install_update(move || {
        if let Some(window) = weak.upgrade() {
            install_update(&window);
        }
    });
    window.window().on_close_requested(|| {
        pause_polling();
        let _ = slint::quit_event_loop();
        slint::CloseRequestResponse::HideWindow
    });
    let timer = Timer::default();
    let weak = window.as_weak();
    timer.start(TimerMode::Repeated, INTERVAL, move || {
        let Some(window) = weak.upgrade() else { return };
        if should_poll(&window) {
            poll(&window, false);
        } else {
            pause_polling();
            window.set_scanning(false);
        }
    });
    window.show()?;
    if preferences.update_autocheck {
        check_updates(&window, true);
    }
    poll(&window, true);
    slint::run_event_loop_until_quit()?;
    Ok(())
}

fn lookup(id: &str) -> Option<Row> {
    STATE.with_borrow(|state| state.rows.iter().find(|row| row.view.id == id).cloned())
}

fn should_poll(window: &BeamDesktop) -> bool {
    let mut pid = 0;
    unsafe { GetWindowThreadProcessId(GetForegroundWindow(), &mut pid) };
    window.window().is_visible() && window.get_poll_enabled() && pid == std::process::id()
}

fn pause_polling() {
    STATE.with_borrow_mut(|state| {
        if state.poll.take().is_some() || state.discovery.is_some() {
            state.discovery.take();
            state.generation = state.generation.wrapping_add(1);
        }
    });
}

fn update_model(window: &BeamDesktop) {
    let query = window.get_query().trim().to_lowercase();
    STATE.with_borrow(|state| {
        let mut offline = 0;
        let mut visible = state
            .rows
            .iter()
            .filter_map(|row| {
                if row.view.offline {
                    offline += 1;
                    if !window.get_show_offline() {
                        return None;
                    }
                }
                (row.view.name.to_lowercase().contains(&query)
                    || row.view.address.to_lowercase().contains(&query)
                    || row.view.beam_id.contains(&query)
                    || row.view.id.to_lowercase().contains(&query))
                .then(|| ComputerTile {
                    computer: row.view.clone(),
                    preview: if row.view.ready && !row.view.offline {
                        state.previews.image(&row.view.id)
                    } else {
                        Default::default()
                    },
                })
            })
            .collect::<Vec<_>>();
        visible.sort_by_key(|row| (row.computer.offline, !row.computer.ready));
        let online = visible
            .iter()
            .take_while(|row| !row.computer.offline)
            .count();
        let before = state.model.iter().collect::<Vec<_>>();
        for edit in host_status::edits(&before, &visible, |a, b| a.computer.id == b.computer.id) {
            match edit {
                Edit::Remove(index) => {
                    state.model.remove(index);
                }
                Edit::Insert(index, row) => state.model.insert(index, visible[row].clone()),
                Edit::Update(index, row) => state.model.set_row_data(index, visible[row].clone()),
            }
        }
        window.set_offline_count(offline);
        window.set_online_count(online as i32);
        let selected = state
            .account
            .as_ref()
            .and_then(|id| {
                state
                    .rows
                    .iter()
                    .find(|row| row.view.id == *id && row.source.is_some())
            })
            .or_else(|| {
                state
                    .rows
                    .iter()
                    .find(|row| row.view.ready && row.source.is_some())
            })
            .or_else(|| state.rows.iter().find(|row| row.source.is_some()));
        window.set_account_id(selected.map(|row| row.view.id.clone()).unwrap_or_default());
        window.set_account_name(
            selected
                .map(|row| row.view.name.clone())
                .unwrap_or_default(),
        );
    });
}

fn poll(window: &BeamDesktop, force: bool) {
    let (generation, scan, discovery, known) = STATE.with_borrow_mut(|state| {
        let scan = if state.poll.is_none() {
            let (stop, cancelled) = tokio::sync::oneshot::channel();
            state.poll = Some(stop);
            Some(cancelled)
        } else {
            None
        };
        let can_discover = state.preferences.unwrap_or_default().auto_discovery;
        let discovery = if state.discovery.is_none()
            && can_discover
            && (force
                || state
                    .last_discovery
                    .is_none_or(|last| last.elapsed() >= Duration::from_secs(8)))
        {
            let (stop, cancelled) = tokio::sync::oneshot::channel();
            state.discovery = Some(stop);
            state.last_discovery = Some(Instant::now());
            Some(cancelled)
        } else {
            None
        };
        (state.generation, scan, discovery, state.rows.clone())
    });
    if let Some(cancelled) = scan {
        window.set_scanning(true);
        let weak = window.as_weak();
        thread::spawn(move || {
            let result = connection_runtime().map(|runtime| runtime.block_on(async {
                let mut ids = HashSet::new();
                let mut rows = Vec::new();
                for (host, source) in load_profiles(None).0.into_iter().filter(|host| !hosts::forgotten(&host.profile.id)).map(|host| {
                    let target = host.connect_target();
                    let mut row = make_row(host.profile.id.clone(), host.profile.name.clone(), host.address(), host.source.clone(), target);
                    row.view.beam_id = host.profile.beam_id.unwrap_or_default().into();
                    (row, host.source)
                }) {
                    ids.insert(host.view.id.to_string());
                    rows.push((host, source));
                }
                for row in known {
                    if !hosts::forgotten(&row.view.id) && ids.insert(row.view.id.to_string()) { rows.push((row.clone(), row.source)); }
                }
                tokio::select! {
                    _ = cancelled => {},
                    _ = host_status::publish_completed(rows.into_iter().map(|(row, source)| check(row, source)), |(row, online, host)| {
                        deliver(&weak, generation, row, online, host);
                    }) => {},
                }
            }));
            let _ = weak.upgrade_in_event_loop(move |window| {
                let current = STATE.with_borrow_mut(|state| {
                    if state.generation != generation {
                        return false;
                    }
                    state.poll.take();
                    true
                });
                if current {
                    window.set_scanning(false);
                    if let Err(error) = result {
                        window.set_message(error.to_string().into());
                    }
                }
            });
        });
    }
    if let Some(cancelled) = discovery {
        let weak = window.as_weak();
        thread::spawn(move || {
            if let Ok(runtime) = connection_runtime() {
                runtime.block_on(async {
                    tokio::select! {
                        _ = cancelled => {},
                        _ = crate::discovery::find_reporting(|host| {
                            if hosts::forgotten(&host.id) { return; }
                            let row = make_row(host.id, host.name, host.address.to_string(), None, None);
                            let id = row.view.id.clone();
                            let _ = weak.upgrade_in_event_loop(move |window| {
                                if lookup(&id).is_none_or(|old| old.source.is_none()) {
                                    apply_result(&window, generation, row, true, None);
                                }
                            });
                        }) => {},
                    }
                });
            }
            let _ = weak.upgrade_in_event_loop(move |_| {
                STATE.with_borrow_mut(|state| {
                    if state.generation == generation {
                        state.discovery.take();
                    }
                });
            });
        });
    }
}

async fn check(mut row: Row, source: Option<Source>) -> (Row, bool, Option<crate::VerifiedHost>) {
    use tokio::time::timeout;
    let address = row.view.address.clone();
    let host_id = row.view.id.clone();
    let limit = if address.parse::<SocketAddr>().is_ok_and(
        |route| matches!(route.ip(), IpAddr::V4(ip) if ip.is_private() || ip.is_loopback()),
    ) {
        Duration::from_millis(750)
    } else {
        Duration::from_millis(1450)
    };
    let secure = async {
        let source = source.as_ref()?;
        crate::probe_saved(&host_id, source.borrowed()).await.ok()
    };
    let public = timeout(limit, async {
        let start = Instant::now();
        let info = crate::probe(&address).await?;
        Ok::<_, Box<dyn std::error::Error + Send + Sync>>((info, start.elapsed()))
    });
    tokio::pin!(public);
    let paired = timeout(limit, secure);
    tokio::pin!(paired);
    let (verified, public_result) = tokio::select! {
        result = &mut paired => {
            let verified = result.ok().flatten();
            let public_result = if verified.is_none() { public.await.ok().and_then(Result::ok) } else { None };
            (verified, public_result)
        },
        result = &mut public => (paired.await.ok().flatten(), result.ok().and_then(Result::ok)),
    };
    row.view.ready = verified.is_some();
    let public_elapsed = public_result
        .filter(|(info, _)| {
            info.uniqueid == row.view.id.as_str()
                && info.beam_server == Some(1)
                && info.discovery_only != Some(1)
        })
        .map(|(_, elapsed)| elapsed);
    if let Some(elapsed) = verified
        .as_ref()
        .map(|host| host.response_time)
        .or(public_elapsed)
    {
        row.view.response_ms = elapsed.as_millis().max(1).to_string().into();
    }
    if let Some(mac) = verified
        .as_ref()
        .and_then(|host| host.info.mac.as_deref())
        .and_then(|mac| hosts::remember_wake_address(&host_id, mac))
    {
        row.mac = Some(mac);
        row.view.can_wake = true;
    }
    let online = row.view.ready || public_elapsed.is_some();
    (row, online, verified)
}

fn make_row(
    id: String,
    name: String,
    address: String,
    source: Option<Source>,
    target: Option<beam_connect::Target>,
) -> Row {
    let mac = hosts::cached_wake_address(&id);
    Row {
        view: Computer {
            id: id.into(),
            name: name.into(),
            address: address.into(),
            ready: false,
            response_ms: "".into(),
            beam_id: "".into(),
            can_wake: mac.is_some(),
            offline: false,
            remote: target.is_some() && source.is_some(),
        },
        source,
        target,
        missing: None,
        mac,
    }
}

fn deliver(
    weak: &Weak<BeamDesktop>,
    generation: u64,
    row: Row,
    online: bool,
    host: Option<crate::VerifiedHost>,
) {
    let _ = weak
        .upgrade_in_event_loop(move |window| apply_result(&window, generation, row, online, host));
}

fn apply_result(
    window: &BeamDesktop,
    generation: u64,
    mut row: Row,
    online: bool,
    host: Option<crate::VerifiedHost>,
) {
    if window.get_busy() || !window.get_poll_enabled() {
        return;
    }
    let expiry = STATE.with_borrow_mut(|state| {
        if state.generation != generation {
            return None;
        }
        let old = state.rows.iter_mut().find(|old| old.view.id == row.view.id);
        if online {
            row.missing = None;
            row.view.offline = false;
            if !row.view.ready {
                state.previews.clear(&row.view.id);
            } else if let Some(host) = host {
                state
                    .previews
                    .schedule(window.as_weak(), row.view.id.clone(), host);
            }
            if let Some(old) = old {
                *old = row;
            } else {
                state.rows.push(row);
            }
            None
        } else if let Some(old) = old {
            if old.missing.is_some() || old.view.offline {
                return None;
            }
            let since = Instant::now();
            old.missing = Some(since);
            Some((row.view.id, since))
        } else {
            row.view.offline = true;
            row.view.response_ms = "".into();
            state.rows.push(row);
            None
        }
    });
    update_model(window);
    if let Some((id, since)) = expiry {
        let weak = window.as_weak();
        Timer::single_shot(OFFLINE_GRACE, move || {
            let Some(window) = weak.upgrade() else { return };
            STATE.with_borrow_mut(|state| {
                if let Some(row) = state
                    .rows
                    .iter_mut()
                    .find(|row| row.view.id == id && row.missing == Some(since))
                {
                    row.view.offline = true;
                    row.view.ready = false;
                    row.view.response_ms = "".into();
                    state.previews.clear(&id);
                }
            });
            update_model(&window);
        });
    }
}

fn open_login(window: &BeamDesktop, row: Option<Row>) {
    window.set_server_address(
        row.as_ref()
            .map(|row| row.view.address.clone())
            .unwrap_or_else(|| window.get_query().trim().into()),
    );
    window.set_auth_host(
        row.as_ref()
            .map(|row| row.view.name.clone())
            .unwrap_or_default(),
    );
    window.set_login_name("".into());
    window.set_login_secret("".into());
    window.set_form_error("".into());
    window.set_pin_code("".into());
    window.set_pin_mode(false);
    window.set_show_password(false);
    STATE.with_borrow_mut(|state| state.auth = row);
    window.set_signing_in(true);
}

fn sign_in(
    window: &BeamDesktop,
    address: String,
    user: String,
    secret: Zeroizing<String>,
    with_pin: bool,
) {
    let paired = STATE.with_borrow(|state| state.auth.clone());
    let pin = if with_pin {
        match crate::enroll::new_pin() {
            Ok(pin) => {
                window.set_pin_code(pin.as_str().into());
                Some(pin)
            }
            Err(error) => {
                window.set_form_error(error.to_string().into());
                return;
            }
        }
    } else {
        None
    };
    window.set_form_error("".into());
    window.set_busy(true);
    pause_polling();
    window.set_scanning(false);
    let weak = window.as_weak();
    let (generation, mut cancelled) = STATE.with_borrow_mut(|state| {
        let (stop, cancelled) = tokio::sync::oneshot::channel();
        state.auth_cancel = Some(stop);
        (state.auth_generation, cancelled)
    });
    thread::spawn(move || {
        let result = (|| {
            let id = paired.as_ref().map(|row| row.view.id.as_str());
            let entered_target = if address.starts_with(crate::invitation::SCHEME) {
                Some(beam_connect::Target::Invitation(
                    crate::invitation::Invitation::parse(&address)?,
                ))
            } else {
                beam_connect::BeamId::parse(&address).map(beam_connect::Target::Id)
            };
            let saved_target = paired.as_ref().and_then(|row| row.target.clone());
            let target = entered_target.or_else(|| {
                paired
                    .as_ref()
                    .filter(|row| row.view.offline && row.view.address == address)
                    .and_then(|row| row.target.clone())
            });
            let runtime = connection_runtime()?;
            let mut tunnel = None;
            let connection = runtime.block_on(async {
                let pair = async {
                    let address = if let Some(target) = &target {
                        beam_connect::switch(target, &mut tunnel)?;
                        beam_connect::wait(
                            tunnel
                                .as_ref()
                                .ok_or_else(|| Error::other("Beam Connect не запущен"))?,
                        )
                        .await?
                    } else {
                        address.clone()
                    };
                    match pin {
                        Some(pin) => crate::enroll::pair_pin(&address, &pin, id).await,
                        None => crate::enroll::pair(&address, &user, &secret, id).await,
                    }
                };
                tokio::select! {
                    biased;
                    _ = &mut cancelled => Ok(None),
                    result = pair => result.map(Some),
                }
            })?;
            let Some(mut connection) = connection else {
                return Ok::<_, Box<dyn std::error::Error + Send + Sync>>(None);
            };
            if let Some(old) = paired.as_ref().and_then(|row| row.source.as_ref())
                && let Ok(previous) = old.borrowed().load(&connection.host.id)
            {
                for route in previous.host.routes {
                    if !connection.host.routes.contains(&route) {
                        connection.host.routes.push(route);
                    }
                }
            }
            let target = target.or(saved_target);
            let path = super::save_paired(connection, target.clone())?;
            let info = crate::native_profile::inspect(&path)?;
            hosts::remember(&info.id)?;
            let source = Some(Source::Protected(path));
            let address = info
                .routes
                .first()
                .map(|(address, port)| {
                    crate::endpoint(address, *port)
                        .map_or_else(|_| address.clone(), |route| route.to_string())
                })
                .unwrap_or(address);
            let mut row = make_row(info.id, info.name, address, source, target);
            row.view.beam_id = info.beam_id.unwrap_or_default().into();
            row.view.ready = tunnel.is_none();
            Ok(Some(row))
        })();
        let _ = weak.upgrade_in_event_loop(move |window| {
            if !STATE.with_borrow_mut(|state| {
                if state.auth_generation != generation {
                    return false;
                }
                state.auth_cancel.take();
                true
            }) {
                return;
            }
            window.set_busy(false);
            window.set_pin_code("".into());
            match result {
                Ok(Some(row)) => {
                    STATE.with_borrow_mut(|state| {
                        state.account = Some(row.view.id.clone());
                        state.previews.clear(&row.view.id);
                    });
                    window.set_signing_in(false);
                    window.set_message("Вход выполнен".into());
                    let generation = STATE.with_borrow(|state| state.generation);
                    apply_result(&window, generation, row, true, None);
                    poll(&window, false);
                }
                Ok(None) => {}
                Err(error) => window.set_form_error(error.to_string().into()),
            }
        });
    });
}

fn sync_preferences(window: &BeamDesktop, prefs: preferences::Settings) {
    let options = settings::read(prefs, session::load_profile_overlay(prefs.full_capture()));
    window.global::<Theme>().set_swiss(!options.full_capture);
    window.set_options(options);
    window.set_show_offline(prefs.show_offline);
    STATE.with_borrow_mut(|state| state.preferences = Some(prefs));
}

struct Editing {
    original: [Options; 2],
    drafts: [Options; 2],
}

fn open_settings(window: &BeamDesktop, page: i32) {
    let prefs = preferences::load().unwrap_or_default();
    let active = usize::from(prefs.full_capture());
    let original = [false, true].map(|full| {
        let mut profile = prefs;
        if profile.full_capture() != full {
            profile.switch_mode();
        }
        settings::read(profile, session::load_profile_overlay(full))
    });
    let options = original[active].clone();
    let drafts = original.clone();
    STATE.with_borrow_mut(|state| state.editing = Some(Editing { original, drafts }));
    window.set_options(options);
    window.set_settings_page(page);
    window.set_form_error("".into());
    window.set_settings_open(true);
}

fn quick_quality(window: &BeamDesktop, index: i32) {
    let was = window.get_options();
    let mut next = was.clone();
    match index {
        0 => (next.width, next.height, next.fps) = (1280, 720, 60),
        1 => (next.width, next.height, next.fps) = (1280, 720, 120),
        2 => (next.width, next.height, next.fps) = (1920, 1080, 60),
        3 => (next.width, next.height, next.fps) = (1920, 1080, 120),
        4 => {
            open_settings(window, 0);
            return;
        }
        _ => return,
    }
    write_settings(window, vec![(was, next)], None);
}

fn write_settings(window: &BeamDesktop, changes: Vec<(Options, Options)>, mode: Option<bool>) {
    let in_settings = window.get_settings_open();
    window.set_busy(true);
    pause_polling();
    let weak = window.as_weak();
    thread::spawn(move || {
        let result = (|| {
            let saved = preferences::edit(|prefs| {
                prefs.initialize_profiles();
                for (was, next) in &changes {
                    settings::apply(prefs, was, next);
                }
                if mode.is_some_and(|full| prefs.full_capture() != full) {
                    prefs.switch_mode();
                }
            })?;
            for (was, next) in changes
                .iter()
                .filter(|(was, next)| settings::overlay_has_changes(was, next))
            {
                session::edit_profile_overlay(was.full_capture, |overlay| {
                    settings::apply_overlay(overlay, was, next)
                })?;
            }
            Ok::<_, Box<dyn std::error::Error + Send + Sync>>(saved)
        })();
        let _ = weak.upgrade_in_event_loop(move |window| {
            window.set_busy(false);
            match result {
                Ok(saved) => {
                    let show_offline = window.get_show_offline();
                    sync_preferences(&window, saved);
                    window.set_show_offline(show_offline);
                    window.set_settings_open(false);
                    if let Some(full) = mode
                        && window.get_options().mode_toasts
                    {
                        window.invoke_show_toast(
                            if full {
                                "Профиль: Полный захват"
                            } else {
                                "Профиль: Рабочий"
                            }
                            .into(),
                            false,
                        );
                    } else if in_settings {
                        window.invoke_show_toast("Настройки сохранены".into(), false);
                    }
                    STATE.with_borrow_mut(|state| state.editing = None);
                    if window.get_poll_enabled() {
                        poll(&window, false);
                    }
                }
                Err(error) if in_settings => window.set_form_error(error.to_string().into()),
                Err(error) if window.get_picker_open() => {
                    window.set_picker_message(error.to_string().into())
                }
                Err(error) => window.set_message(error.to_string().into()),
            }
        });
    });
}

fn check_updates(window: &BeamDesktop, automatic: bool) {
    window.set_update_status("".into());
    window.set_update_available(false);
    window.set_checking_updates(true);
    let weak = window.as_weak();
    thread::spawn(move || {
        let (status, release) = match updates::check() {
            Ok(Some(release)) => {
                let products = if release.combined {
                    "клиент и сервер"
                } else {
                    "клиент"
                };
                (
                    format!("Доступна версия {} · {products}", release.version),
                    Some(release),
                )
            }
            Ok(None) => ("Установлена актуальная версия".to_owned(), None),
            Err(error) => (format!("Не удалось проверить обновления. {error}"), None),
        };
        let _ = weak.upgrade_in_event_loop(move |window| {
            let install = automatic
                && release.as_ref().is_some_and(|r| r.combined)
                && window.window().is_visible()
                && !window.get_busy()
                && window.get_poll_enabled()
                && STATE.with_borrow(|s| {
                    s.preferences
                        .is_some_and(|p| p.update_autocheck && p.update_autoinstall)
                });
            window.set_update_available(release.is_some());
            STATE.with_borrow_mut(|state| state.release = release);
            window.set_update_status(status.into());
            window.set_checking_updates(false);
            if install {
                install_update(&window);
            }
        });
    });
}

fn install_update(window: &BeamDesktop) {
    let Some(release) = STATE.with_borrow_mut(|state| state.release.take()) else {
        return;
    };
    window.set_update_available(false);
    window.set_installing_update(true);
    window.set_update_status("Скачиваем и проверяем установщик Beam…".into());
    let weak = window.as_weak();
    thread::spawn(move || {
        let result = updates::download(release).and_then(|installer| installer.launch());
        let _ = weak.upgrade_in_event_loop(move |window| {
            window.set_installing_update(false);
            match result {
                Ok(()) => {
                    pause_polling();
                    let _ = slint::quit_event_loop();
                }
                Err(error) => {
                    window.set_update_status(
                        format!("Не удалось установить обновление. {error}").into(),
                    );
                    window.invoke_show_toast("Обновление не установлено".into(), true);
                }
            }
        });
    });
}

#[derive(Clone, Copy)]
enum HostAction {
    Forget,
    SignOut,
}

fn host_action(window: &BeamDesktop, id: slint::SharedString, action: HostAction) {
    let Some(row) = lookup(&id) else { return };
    pause_polling();
    window.set_busy(true);
    window.set_scanning(false);
    let weak = window.as_weak();
    let id = id.to_string();
    thread::spawn(move || {
        let result = (|| -> Result<&'static str> {
            match action {
                HostAction::Forget => {
                    hosts::forget(&id)?;
                    Ok("Компьютер удалён")
                }
                HostAction::SignOut => {
                    let source = row
                        .source
                        .ok_or_else(|| Error::other("На этом компьютере нет активного аккаунта"))?;
                    let profile = source
                        .profiles()?
                        .into_iter()
                        .find(|profile| profile.id == id)
                        .ok_or_else(|| Error::other("Локальная учётная запись не найдена"))?;
                    let (_, confirmed) = super::sign_out_host(profile, source, row.view.ready)?;
                    Ok(if confirmed {
                        "Выход выполнен"
                    } else {
                        "Выход выполнен на этом устройстве"
                    })
                }
            }
        })();
        let _ = weak.upgrade_in_event_loop(move |window| {
            window.set_busy(false);
            match result {
                Ok(message) => {
                    STATE.with_borrow_mut(|state| {
                        state.account = None;
                        state
                            .previews
                            .clear(&slint::SharedString::from(id.as_str()));
                        match action {
                            HostAction::Forget => {
                                state.rows.retain(|row| row.view.id != id.as_str())
                            }
                            HostAction::SignOut => {
                                if let Some(row) =
                                    state.rows.iter_mut().find(|row| row.view.id == id.as_str())
                                {
                                    row.source = None;
                                    row.view.ready = false;
                                    row.view.remote = false;
                                }
                            }
                        }
                    });
                    update_model(&window);
                    window.set_message(message.into());
                }
                Err(error) => window.set_message(error.to_string().into()),
            }
            poll(&window, true);
        });
    });
}

struct SessionProfile(PathBuf);

impl Drop for SessionProfile {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

struct Prepared {
    id: String,
    snapshot: SessionProfile,
    desktop: Desktop,
    _tunnel: Option<beam_connect::Tunnel>,
}

fn prepare_displays(window: &BeamDesktop, row: Row) {
    let Some(source) = row.source else { return };
    STATE.with_borrow_mut(|state| state.account = Some(row.view.id.clone()));
    window.set_busy(true);
    window.set_picker_open(true);
    window.set_picker_host(row.view.name);
    window.set_picker_message("Получаем список экранов…".into());
    pause_polling();
    window.set_scanning(false);
    let weak = window.as_weak();
    thread::spawn(move || {
        let result = (|| -> Result<Prepared> {
            let id = row.view.id.to_string();
            let mut connection = source.borrowed().load(&id)?;
            let mut tunnel = None;
            if !row.view.ready
                && let Some(target) = row.target.as_ref()
            {
                beam_connect::switch(target, &mut tunnel)?;
                let address = connection_runtime()?.block_on(beam_connect::wait(
                    tunnel
                        .as_ref()
                        .ok_or_else(|| Error::other("Beam Connect не запущен"))?,
                ))?;
                let route = crate::endpoint(&address, beam_protocol::DEFAULT_HTTP_PORT)?;
                connection.host.routes.insert(
                    0,
                    (
                        route.host().trim_matches(['[', ']']).to_owned(),
                        route.port_u16().unwrap_or(beam_protocol::DEFAULT_HTTP_PORT),
                    ),
                );
            }
            let directory = super::client_directory()?.join("Active");
            std::fs::create_dir_all(&directory)?;
            let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
            let snapshot = SessionProfile(directory.join(format!(
                "session-{}-{stamp}.beamprofile",
                std::process::id()
            )));
            crate::native_profile::save(&snapshot.0, connection)?;
            let desktop = fetch_screens(&Source::Protected(snapshot.0.clone()), &id)?;
            if desktop.screens.is_empty() {
                return Err(Error::other("Сервер не предоставил доступных экранов.").into());
            }
            Ok(Prepared {
                id,
                snapshot,
                desktop,
                _tunnel: tunnel,
            })
        })();
        let _ = weak.upgrade_in_event_loop(move |window| {
            window.set_busy(false);
            match result {
                Ok(prepared) => {
                    let mut cards: Vec<_> = prepared
                        .desktop
                        .screens
                        .iter()
                        .map(displays::card)
                        .collect();
                    if !cards.iter().any(|card| card.is_virtual) {
                        cards.push(Display {
                            is_virtual: true,
                            title: "Виртуальный экран".into(),
                            details: "Недоступен на сервере".into(),
                            ..Default::default()
                        });
                    }
                    let shapes = displays::monitor_shapes(&prepared.desktop.screens);
                    window.set_displays(ModelRc::new(VecModel::from(cards)));
                    window.set_monitor_shapes(ModelRc::new(VecModel::from(shapes)));
                    window.set_picker_message("".into());
                    STATE.with_borrow_mut(|state| state.prepared = Some(prepared));
                }
                Err(error) => {
                    window.set_picker_message(error.to_string().into());
                    window.invoke_show_toast("Не удалось получить список экранов".into(), true);
                }
            }
        });
    });
}

fn release_picker(window: &BeamDesktop) {
    if let Some(prepared) = STATE.with_borrow_mut(|state| state.prepared.take()) {
        // Stopping Beam Connect can wait for its helper process.
        thread::spawn(move || drop(prepared));
    }
    window.set_picker_open(false);
    window.set_picker_message("".into());
    window.set_displays(ModelRc::default());
    window.set_monitor_shapes(ModelRc::default());
}

fn launch_display(window: &BeamDesktop, screen: i32) {
    if window.get_busy() {
        return;
    }
    let Some((prepared, mut prefs)) = STATE.with_borrow_mut(|state| {
        let prepared = state.prepared.as_ref()?;
        if !prepared.desktop.screens.iter().any(|app| app.id == screen) {
            return None;
        }
        Some((
            state.prepared.take()?,
            state.preferences.unwrap_or_default(),
        ))
    }) else {
        return;
    };
    prefs.view_only |= !prepared.desktop.can_control;
    window.set_busy(true);
    window.set_picker_message(Stage::Prepare.title().into());
    let weak = window.as_weak();
    thread::spawn(move || {
        let source = Source::Protected(prepared.snapshot.0.clone());
        let host_id = slint::SharedString::from(prepared.id.as_str());
        let result = run_viewer_with(&source, &prepared.id, screen, prefs, true, |stage| {
            handle_stage(&weak, stage)
        });
        let result = result.map_err(|error| (prepared, error));
        let _ = weak.upgrade_in_event_loop(move |window| {
            window.set_busy(false);
            if let Some(position) = STATE.with_borrow_mut(|state| state.session_position.take()) {
                window.window().set_position(position);
            }
            match result {
                Ok(()) => {
                    STATE.with_borrow_mut(|state| state.previews.refresh(Some(&host_id)));
                    release_picker(&window);
                    window.set_message("Сеанс завершён".into());
                }
                Err((prepared, error)) => {
                    STATE.with_borrow_mut(|state| state.prepared = Some(prepared));
                    window.set_picker_message(error.to_string().into());
                    window.invoke_show_toast("Сеанс прерван".into(), true);
                }
            }
            let _ = window.show();
            if window.get_poll_enabled() {
                poll(&window, false);
            }
        });
    });
}

fn handle_stage(weak: &Weak<BeamDesktop>, stage: Stage) -> bool {
    let (send, receive) = mpsc::sync_channel(1);
    if weak
        .upgrade_in_event_loop(move |window| {
            window.set_picker_message(stage.title().into());
            let hidden = if stage == Stage::Showing && window.window().is_visible() {
                STATE.with_borrow_mut(|state| {
                    state.session_position = Some(window.window().position())
                });
                window.hide().is_ok()
            } else {
                true
            };
            let _ = send.send(hidden);
        })
        .is_err()
    {
        return false;
    }
    if stage == Stage::Showing {
        receive
            .recv_timeout(Duration::from_secs(3))
            .unwrap_or(false)
    } else {
        true
    }
}
