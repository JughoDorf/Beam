use std::{
    cell::RefCell,
    env,
    ffi::OsString,
    fs,
    io::{self, Error, ErrorKind, Read},
    os::windows::{ffi::OsStringExt, process::CommandExt},
    path::{Path, PathBuf},
    process::{Command, Stdio},
    ptr,
    sync::{
        Arc,
        atomic::{AtomicU8, Ordering},
        mpsc::{self, Receiver, TryRecvError},
    },
    thread,
    time::{Duration, Instant},
};

use beam_protocol::{Result, applist::App};
use windows_sys::Win32::{
    Foundation::{HWND, LPARAM, WPARAM},
    Graphics::Gdi::InvalidateRect,
    System::{
        Console::{FreeConsole, GetConsoleProcessList},
        LibraryLoader::GetModuleHandleW,
        SystemServices::{SS_NOTIFY, SS_OWNERDRAW},
    },
    UI::{
        Controls::Dialogs::{
            GetOpenFileNameW, OFN_EXPLORER, OFN_FILEMUSTEXIST, OFN_NOCHANGEDIR, OFN_PATHMUSTEXIST,
            OPENFILENAMEW,
        },
        Controls::{EM_SETLIMITTEXT, EM_SETREADONLY},
        Input::KeyboardAndMouse::{EnableWindow, IsWindowEnabled, SetFocus},
        WindowsAndMessaging::*,
    },
};
use zeroize::Zeroizing;

use crate::{
    ProfileSource,
    beam_connect::{self, BeamId, Target, Tunnel},
    discovery, enroll,
    invitation::{self, Invitation},
    launch_progress::{self, Stage},
    native_profile, probe_saved, profiles, updates,
};

mod cards;
#[cfg(feature = "native-ui")]
mod host_status;
mod icons;
mod layout;
mod menus;
#[cfg(feature = "native-ui")]
mod modern;
mod monitor;
mod preferences;
mod scenes;
mod settings_view;
mod theme;

#[cfg(feature = "native-ui")]
pub use modern::run as run_native;

const HOST: i32 = 101;
const OPEN: i32 = 103;
const REFRESH: i32 = 104;
const AUDIO: i32 = 105;
const STATUS: i32 = 106;
const ADD: i32 = 107;
const TITLE: i32 = 108;
const ADDRESS: i32 = 109;
const USER: i32 = 110;
const PASSWORD: i32 = 111;
const RESOLUTION: i32 = 112;
const FRAMERATE: i32 = 113;
const BITRATE: i32 = 114;
const SEARCH: i32 = 115;
const SETTINGS: i32 = 116;
const QUALITY: i32 = 117;
const MODE: i32 = 118;
const VIEW_ONLY: i32 = 119;
const SEARCH_LABEL: i32 = 122;
const PIP: i32 = 124;
const DECODER: i32 = 125;
const CODEC: i32 = 126;
const CONNECT_STOP: i32 = 127;
const UPDATES: i32 = 128;
const UPDATE_AUTOCHECK: i32 = 129;
const UPDATE_AUTOINSTALL: i32 = 130;
const ADAPTIVE_NETWORK: i32 = 131;
const FULLSCREEN: i32 = 155;
const HOST_RIGHT: i32 = 156;
const GRID_TOGGLE: i32 = 157;
const WORK_MODE: i32 = 166;
const FULL_MODE: i32 = 167;
const LIST_TOGGLE: i32 = 168;
const SEARCH_DISCOVER: i32 = 169;
const FOOTER: i32 = 170;
const OFFLINE_TOGGLE: i32 = 171;
const ACCOUNT_SIGN_OUT: i32 = 172;
const QUALITY_BITRATE: i32 = 175;
const QUALITY_MORE: i32 = 176;
const BITRATE_TRACK: i32 = 177;
const SCALE_TRACK: i32 = 178;
const OPACITY_TRACK: i32 = 179;
const DISPLAY_BACK: i32 = 180;
const DISPLAY_TITLE: i32 = 181;
const DISPLAY_AREA: i32 = 182;
const LOADING_VIEW: i32 = 183;
const SEARCH_TIMER: usize = 2;
const DISCOVERY_TIMER: usize = 3;
const JOB_TIMER: usize = 1;
const UPDATE_TIMER: usize = 4;
const MONITOR_TIMER: usize = 5;
const UPDATE_INTERVAL: u32 = 60_000;
const CREATE_NO_WINDOW: u32 = 0x08000000;

#[derive(Clone, PartialEq, Eq)]
enum Source {
    Qt(Option<PathBuf>),
    Protected(PathBuf),
}

impl Source {
    fn borrowed(&self) -> ProfileSource<'_> {
        match self {
            Self::Qt(path) => ProfileSource::Qt(path.as_deref()),
            Self::Protected(path) => ProfileSource::Native(path),
        }
    }

    fn profiles(&self) -> Result<Vec<profiles::Profile>> {
        match self {
            Self::Qt(ini) => profiles::list(ini.as_deref()),
            Self::Protected(path) => Ok(vec![native_profile::inspect(path)?]),
        }
    }

    fn append_args(&self, command: &mut Command) {
        self.borrowed().append_args(command);
    }
}

struct Desktop {
    screens: Arc<[App]>,
    can_control: bool,
}

struct SessionLaunch {
    title: String,
    progress: Arc<AtomicU8>,
    previous: scenes::Page,
    hidden: bool,
}

#[derive(Clone)]
struct Host {
    profile: profiles::Profile,
    source: Option<Source>,
}

impl Host {
    fn address(&self) -> String {
        let Some((address, port)) = self.profile.routes.first() else {
            return String::new();
        };
        crate::endpoint(address, *port)
            .map(|route| route.to_string())
            .unwrap_or_else(|_| address.clone())
    }

    fn connect_target(&self) -> Option<Target> {
        if let Some(invitation) = &self.profile.beam_invitation {
            return Some(Target::Invitation(invitation.clone()));
        }
        self.profile
            .beam_id
            .as_deref()
            .and_then(BeamId::parse)
            .map(Target::Id)
    }

    fn uses_beam_connect(&self) -> bool {
        self.profile.beam_invitation.is_some() || self.profile.beam_id.is_some()
    }
}

struct Credentials {
    address: String,
    expected_host: Option<String>,
    user: String,
    password: Zeroizing<String>,
}

struct SignIn {
    credentials: Credentials,
    target: Option<Target>,
}

enum Job {
    Screens(Result<Desktop>, ScreenIntent),
    Session(Result<()>),
    Paired(Result<String>),
    SignedOut(Result<(String, bool)>),
    PairedThroughTunnel(Result<String>, Option<Tunnel>),
    LoadedThroughTunnel(Result<Desktop>, Option<Tunnel>, ScreenIntent),
    TunnelStopped(Result<()>, Option<Tunnel>),
    UpdateDownloaded(io::Result<updates::Installer>),
    UpdateLaunched(updates::Installer, io::Result<()>),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ScreenIntent {
    Load,
    Choose,
    Connect,
}

struct Launcher {
    imported: Option<Source>,
    hosts: Vec<Host>,
    visible_hosts: Vec<usize>,
    grid_cards: bool,
    monitor: monitor::Monitor,
    screens: Arc<[App]>,
    page: scenes::Page,
    launch: Option<SessionLaunch>,
    can_control: Option<bool>,
    pending: Option<Receiver<Job>>,
    discovered: Vec<discovery::Host>,
    discovery: Option<Receiver<Result<Vec<discovery::Host>>>>,
    tunnel: Option<Tunnel>,
    update_check: Option<Receiver<io::Result<Option<updates::Release>>>>,
    update_manual: bool,
    update_attempt: Option<Instant>,
    update_offer: Option<updates::Release>,
    installer: Option<updates::Installer>,
    saved_preferences: preferences::Settings,
}

fn detach_standalone_console() {
    // Explorer gives a console executable its own transient console. A caller
    // already running in PowerShell or cmd keeps that terminal attached.
    let mut console_process = [0; 2];
    unsafe {
        if GetConsoleProcessList(console_process.as_mut_ptr(), 2) == 1
            && console_process[0] == std::process::id()
        {
            FreeConsole();
        }
    }
}

pub fn run() -> Result<()> {
    detach_standalone_console();

    let saved_preferences = preferences::load().unwrap_or_default();
    theme::select(saved_preferences.appearance);
    let state = RefCell::new(Launcher {
        imported: None,
        hosts: Vec::new(),
        visible_hosts: Vec::new(),
        grid_cards: false,
        monitor: monitor::Monitor::default(),
        screens: Arc::default(),
        page: scenes::Page::Hosts,
        launch: None,
        can_control: None,
        pending: None,
        discovered: Vec::new(),
        discovery: None,
        tunnel: None,
        update_check: None,
        update_manual: false,
        update_attempt: None,
        update_offer: None,
        installer: None,
        saved_preferences,
    });
    let _dpi = layout::DpiContext::for_launcher();
    let _font = theme::Font::load();
    let template = dialog_template(MAIN_WIDTH, MAIN_HEIGHT, "Beam", &MAIN_ITEMS, true);
    let result = unsafe {
        DialogBoxIndirectParamW(
            GetModuleHandleW(ptr::null()),
            template.as_ptr().cast(),
            ptr::null_mut(),
            Some(dialog_proc),
            &state as *const RefCell<Launcher> as isize,
        )
    };
    if result == -1 {
        let error = Error::last_os_error();
        let title = wide("Beam");
        let message = wide(&format!("Не удалось открыть окно Beam. {error}"));
        unsafe {
            MessageBoxW(
                ptr::null_mut(),
                message.as_ptr(),
                title.as_ptr(),
                MB_OK | MB_ICONERROR,
            );
        }
        return Err(error.into());
    }
    Ok(())
}

unsafe extern "system" fn dialog_proc(
    window: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> isize {
    if message == WM_INITDIALOG {
        unsafe { SetWindowLongPtrW(window, GWLP_USERDATA, lparam) };
        theme::init(window);
    }
    if let Some(value) = theme::handle(window, message, wparam, lparam) {
        return value;
    }
    if message == WM_GETMINMAXINFO {
        return layout::handle(window, message, wparam, lparam, false);
    }
    let state = unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) } as *const RefCell<Launcher>;
    if matches!(message, WM_SIZE | layout::REFLOW) {
        return match unsafe { state.as_ref() }.and_then(|state| state.try_borrow_mut().ok()) {
            Some(mut state) => state.resize(window, message, wparam),
            None => 0,
        };
    }
    if message == WM_DPICHANGED {
        // The dialog manager scales the font and frame before custom anchoring.
        unsafe { PostMessageW(window, layout::REFLOW, 0, 0) };
        return 0;
    }
    if !matches!(
        message,
        WM_INITDIALOG | WM_COMMAND | WM_TIMER | WM_CLOSE | cards::COMMAND
    ) {
        return 0;
    }
    let Some(state) = (unsafe { state.as_ref() }) else {
        return 0;
    };
    // Sending a control message may dispatch another notification synchronously.
    let Ok(mut state) = state.try_borrow_mut() else {
        return 0;
    };
    match message {
        WM_INITDIALOG => {
            for id in [HOST, HOST_RIGHT] {
                cards::install(unsafe { GetDlgItem(window, id) });
            }
            scenes::install(window);
            layout::initial_size(window);
            theme::install_search(window);
            state.resize(window, layout::REFLOW, 0);
            state.update_session_controls(window);
            enable(window, CONNECT_STOP, false);
            combo(window, SEARCH, EM_SETLIMITTEXT, 256, 0);
            unsafe { PostMessageW(window, layout::REFLOW, 0, 0) };
            state.load_hosts(window);
            if state.saved_preferences.auto_discovery {
                state.discover(window);
            }
            unsafe { SetTimer(window, MONITOR_TIMER, 650, None) };
            if state.saved_preferences.update_autocheck {
                unsafe { SetTimer(window, UPDATE_TIMER, 4500, None) };
            }
            unsafe { SetFocus(GetDlgItem(window, ADD)) };
            return 0;
        }
        cards::COMMAND if state.pending.is_none() => {
            state.card_command(window, cards::Card::from_command(wparam), lparam)
        }
        WM_CLOSE => state.close(window),
        WM_TIMER if wparam == JOB_TIMER => state.poll(window),
        WM_TIMER if wparam == DISCOVERY_TIMER => state.poll_discovery(window),
        WM_TIMER if wparam == UPDATE_TIMER => state.poll_updates(window),
        WM_TIMER if wparam == MONITOR_TIMER => state.monitor_hosts(window),
        WM_TIMER if wparam == SEARCH_TIMER => {
            unsafe { KillTimer(window, SEARCH_TIMER) };
            if state.pending.is_none() && state.page == scenes::Page::Hosts {
                let selection = state.selection(window);
                let id = selection.as_ref().map(|(id, _)| id.clone());
                state.filter_hosts(window, id.as_deref(), None, selection);
            }
        }
        WM_COMMAND => {
            let control = (wparam & 0xffff) as i32;
            let notification = ((wparam >> 16) & 0xffff) as u32;
            if control == DISPLAY_BACK
                || (control == IDCANCEL && state.page == scenes::Page::Screens)
            {
                state.set_page(window, scenes::Page::Hosts);
                status(window, "");
                if let Some(card) = cards::selected(window) {
                    card.select(window, true);
                }
            } else if control == IDCANCEL {
                state.close(window);
            } else if state.pending.is_none() {
                match control {
                    HOST | HOST_RIGHT if notification == LBN_SELCHANGE => {
                        if let Some(card) = cards::selected_in(window, control) {
                            card.select(window, card.control != control);
                            state.clear_screens(window);
                            enable(window, IDOK, true);
                            status(window, "");
                        }
                    }
                    HOST | HOST_RIGHT if notification == LBN_DBLCLK => state.open_screens(window),
                    SEARCH if notification == EN_CHANGE as u32 => {
                        unsafe { SetTimer(window, SEARCH_TIMER, 240, None) };
                    }
                    SEARCH_LABEL if notification == STN_CLICKED => {
                        unsafe { SetFocus(GetDlgItem(window, SEARCH)) };
                    }
                    ADD => state.pair(window, None),
                    OPEN => state.open(window),
                    CONNECT_STOP => state.disconnect_tunnel(window),
                    UPDATES => state.update(window),
                    REFRESH | SEARCH_DISCOVER => {
                        state.clear_screens(window);
                        state.load_hosts(window);
                        state.monitor.refresh();
                        state.discover(window);
                    }
                    OFFLINE_TOGGLE => state.toggle_offline(window),
                    ACCOUNT_SIGN_OUT => {
                        if let Some(host) = state.selected_host(window).cloned() {
                            state.sign_out(window, &host);
                        }
                    }
                    SETTINGS => state.edit_preferences(window),
                    QUALITY => state.edit_quick_quality(window),
                    GRID_TOGGLE | LIST_TOGGLE => {
                        let mut settings = state.saved_preferences;
                        settings.grid_cards = control == GRID_TOGGLE;
                        state.store_preferences(settings);
                        state.resize(window, layout::REFLOW, 0);
                    }
                    AUDIO => state.toggle_audio(window),
                    FULLSCREEN => state.toggle_fullscreen(window),
                    WORK_MODE | FULL_MODE => state.select_mode(window, control == FULL_MODE),
                    PIP => state.toggle_pip(window),
                    VIEW_ONLY if state.can_control != Some(false) => state.toggle_view_only(window),
                    control
                        if control >= scenes::SCREEN_FIRST
                            && state.page == scenes::Page::Screens =>
                    {
                        state.start_screen(window, (control - scenes::SCREEN_FIRST) as usize);
                    }
                    IDOK => state.connect(window),
                    _ => return 0,
                }
            }
        }
        _ => return 0,
    }
    1
}

impl Launcher {
    fn monitor_hosts(&mut self, window: HWND) {
        if self.page != scenes::Page::Hosts
            || self.pending.is_some()
            || unsafe { IsIconic(window) != 0 || IsWindowVisible(window) == 0 }
        {
            self.monitor.cancel();
            return;
        }
        let tunnel = self.tunnel.as_ref();
        let changed = self.monitor.tick(
            window,
            &self.hosts,
            &self.visible_hosts,
            self.grid_cards,
            |host| {
                tunnel
                    .zip(host.connect_target())
                    .is_some_and(|(tunnel, target)| tunnel.connects(&target))
            },
        );
        if changed && !self.saved_preferences.show_offline {
            self.refilter_status(window);
        }
    }

    fn refilter_status(&mut self, window: HWND) {
        let old = self.selection(window);
        let id = old.as_ref().map(|(id, _)| id.clone());
        let anchor = unsafe { GetDlgItem(window, HOST) };
        let scroll = cards::offset(anchor);
        let height = theme::host_height(window);
        let columns = if self.grid_cards { 2 } else { 1 };
        let start = (scroll / height) as usize * columns;
        let anchor_hosts: Vec<_> = self
            .visible_hosts
            .iter()
            .skip(start)
            .take(columns + 1)
            .copied()
            .collect();
        self.filter_hosts(window, id.as_deref(), None, old);
        let adjusted = anchor_hosts
            .iter()
            .find_map(|index| self.visible_hosts.binary_search(index).ok())
            .map_or(scroll, |slot| {
                (slot / columns) as i32 * height + scroll % height
            });
        cards::restore_scroll(anchor, adjusted);
        cards::sync_scroll(anchor);
    }

    fn toggle_offline(&mut self, window: HWND) {
        let mut settings = self.saved_preferences;
        settings.show_offline = !settings.show_offline;
        self.store_preferences(settings);
        self.refilter_status(window);
    }

    fn set_page(&mut self, window: HWND, page: scenes::Page) {
        self.page = page;
        let hosts = page == scenes::Page::Hosts;
        let screens = page == scenes::Page::Screens;
        let loading = page == scenes::Page::Loading;
        for id in [
            TITLE,
            SEARCH,
            SEARCH_LABEL,
            SEARCH_DISCOVER,
            REFRESH,
            ADD,
            COMPUTERS_LABEL,
            OFFLINE_TOGGLE,
            HOST,
        ] {
            show(window, id, hosts);
        }
        let swiss = self.saved_preferences.appearance.style == theme::Style::Swiss;
        for id in [GRID_TOGGLE, LIST_TOGGLE, FOOTER] {
            show(window, id, hosts && swiss);
        }
        show(window, HOST_RIGHT, hosts && self.grid_cards);
        self.update_account_button(window);
        for id in [DISPLAY_BACK, DISPLAY_TITLE, DISPLAY_AREA] {
            show(window, id, screens);
        }
        for id in [
            SETTINGS, FULL_MODE, WORK_MODE, VIEW_ONLY, FULLSCREEN, AUDIO, PIP, QUALITY,
        ] {
            show(window, id, !loading);
        }
        show(window, LOADING_VIEW, loading);
        if loading {
            show(window, STATUS, false);
        }
        self.resize(window, layout::REFLOW, 0);
    }

    fn set_loading(&mut self, window: HWND, title: &str, stage: &str, hint: &str) {
        let title = title.replace(['\r', '\n', '\t'], " ");
        label(window, LOADING_VIEW, &format!("{title}\t{stage}\t{hint}"));
        self.set_page(window, scenes::Page::Loading);
    }

    fn refresh_loading(&mut self, window: HWND) {
        if self.page != scenes::Page::Loading {
            return;
        }
        if let Some(launch) = self.launch.as_mut() {
            let stage =
                Stage::from_code(launch.progress.load(Ordering::Acquire)).unwrap_or_default();
            if stage == Stage::Ready {
                if !launch.hidden {
                    launch.hidden = true;
                    unsafe { ShowWindow(window, SW_HIDE) };
                }
                return;
            }
            label(
                window,
                LOADING_VIEW,
                &format!(
                    "{}\t{}\tCtrl+Alt+Shift+Q — завершить сеанс",
                    launch.title,
                    stage.title()
                ),
            );
        }
        unsafe { InvalidateRect(GetDlgItem(window, LOADING_VIEW), ptr::null(), 0) };
    }

    fn resize(&mut self, window: HWND, message: u32, wparam: WPARAM) -> isize {
        if message == WM_SIZE && wparam == SIZE_MINIMIZED as usize {
            return 0;
        }
        let narrow = layout::logical_width(window) < 760;
        label(
            window,
            VIEW_ONLY,
            if narrow {
                "Просмотр"
            } else {
                "Только просмотр"
            },
        );
        label(
            window,
            FULLSCREEN,
            if narrow {
                "Полный экран"
            } else {
                "Во весь экран"
            },
        );
        if self.page != scenes::Page::Hosts {
            let result = layout::handle(window, message, wparam, 0, self.grid_cards);
            scenes::arrange(window);
            return result;
        }
        let swiss = self.saved_preferences.appearance.style == theme::Style::Swiss;
        let grid = swiss && self.saved_preferences.grid_cards && layout::grid_fits(window);
        for id in [GRID_TOGGLE, LIST_TOGGLE, FOOTER] {
            show(window, id, swiss);
        }
        theme::set_active(window, GRID_TOGGLE, self.saved_preferences.grid_cards);
        theme::set_active(window, LIST_TOGGLE, !self.saved_preferences.grid_cards);
        cards::change_columns(window, grid);
        let result = layout::handle(window, message, wparam, 0, grid);
        if self.grid_cards != grid {
            let host = cards::selected(window).and_then(|card| card.host_index(window));
            let focus = cards::focused(window);
            self.grid_cards = grid;
            // Resize redistributes the same records. An in-flight screen lookup
            // still belongs to the selected host and can finish normally.
            self.populate_cards(window, host, focus);
        } else {
            cards::update_scrollbars(window, self.grid_cards);
            cards::sync_scroll(unsafe { GetDlgItem(window, HOST_RIGHT) });
        }
        result
    }

    fn discover(&mut self, window: HWND) {
        if self.discovery.is_some() {
            return;
        }
        if unsafe { SetTimer(window, DISCOVERY_TIMER, 160, None) } == 0 {
            return;
        }
        let (send, receive) = mpsc::channel();
        let worker = thread::Builder::new()
            .name("Beam discovery".into())
            .spawn(move || {
                let result = (|| {
                    tokio::runtime::Builder::new_current_thread()
                        .enable_all()
                        .build()?
                        .block_on(discovery::find())
                })();
                let _ = send.send(result);
            });
        if worker.is_err() {
            unsafe { KillTimer(window, DISCOVERY_TIMER) };
            return;
        }
        self.discovery = Some(receive);
        label(window, REFRESH, "Поиск компьютеров…");
    }

    fn poll_discovery(&mut self, window: HWND) {
        if self.page != scenes::Page::Hosts || self.pending.is_some() {
            return;
        }
        let Some(receiver) = &self.discovery else {
            return;
        };
        let result = receiver.try_recv();
        if matches!(result, Err(TryRecvError::Empty)) {
            return;
        }
        self.discovery = None;
        unsafe { KillTimer(window, DISCOVERY_TIMER) };
        label(window, REFRESH, "Обновить");
        match result {
            Ok(Ok(found)) => {
                self.discovered = found;
                self.load_hosts(window);
            }
            Ok(Err(error)) => eprintln!("Поиск компьютеров: {error}"),
            Err(_) => eprintln!("Фоновый поиск компьютеров завершился"),
        }
    }

    fn load_hosts(&mut self, window: HWND) {
        let previous = self
            .selected_host(window)
            .map(|host| host.profile.id.clone());
        self.select_hosts(window, previous.as_deref());
    }

    fn select_hosts(&mut self, window: HWND, preferred: Option<&str>) {
        let (hosts, issue) = load_profiles(self.imported.as_ref());
        let mut hosts = hosts;
        let saved_ids: std::collections::HashSet<_> =
            hosts.iter().map(|host| host.profile.id.clone()).collect();
        hosts.extend(
            self.discovered
                .iter()
                .filter(|found| !saved_ids.contains(&found.id))
                .map(|found| Host {
                    profile: profiles::Profile {
                        id: found.id.clone(),
                        name: found.name.clone(),
                        routes: vec![(found.address.ip().to_string(), found.address.port())],
                        server_pin: None,
                        beam_id: None,
                        beam_invitation: None,
                    },
                    source: None,
                }),
        );
        hosts.sort_by_cached_key(|host| host.profile.name.to_lowercase());
        let old_selection = self.selection(window);
        self.monitor.reconcile(&self.hosts, &hosts);
        self.hosts = hosts;
        self.filter_hosts(window, preferred, issue.as_deref(), old_selection);
    }

    fn filter_hosts(
        &mut self,
        window: HWND,
        preferred: Option<&str>,
        issue: Option<&str>,
        old: Option<(String, Option<Source>)>,
    ) {
        let query = field_text(window, SEARCH, 256).trim().to_lowercase();
        let queried_id = BeamId::parse(&query);
        self.visible_hosts.clear();
        let mut selected = None;
        for (index, host) in self.hosts.iter().enumerate() {
            if !self.saved_preferences.show_offline && monitor::offline(&host.profile.id) {
                continue;
            }
            if !query.is_empty()
                && !host.profile.name.to_lowercase().contains(&query)
                && !host.address().to_lowercase().contains(&query)
                && !queried_id.is_some_and(|id| {
                    host.profile.beam_id.as_deref().and_then(BeamId::parse) == Some(id)
                })
            {
                continue;
            }
            if preferred == Some(host.profile.id.as_str()) {
                selected = Some(index);
            }
            self.visible_hosts.push(index);
        }
        self.populate_cards(window, selected, cards::focused(window));
        label(
            window,
            OFFLINE_TOGGLE,
            if self.saved_preferences.show_offline {
                "Все компьютеры"
            } else {
                "Только в сети"
            },
        );
        if self.selected_host(window).is_none() {
            self.clear_screens(window);
            let message = if query.is_empty() {
                issue.unwrap_or(if self.hosts.is_empty() {
                    "Добавьте компьютер, чтобы начать."
                } else {
                    "Пока нет доступных компьютеров."
                })
            } else {
                "По этому запросу компьютеры не найдены."
            };
            status(window, message);
            return;
        }
        if !self.screens.is_empty()
            && self
                .selected_host(window)
                .zip(old.as_ref())
                .is_some_and(|(host, (id, source))| {
                    host.profile.id == *id && host.source == *source
                })
        {
            return;
        }
        self.clear_screens(window);
        enable(window, IDOK, true);
        status(window, "");
    }

    fn populate_cards(&self, window: HWND, preferred: Option<usize>, focus: bool) {
        cards::clear(window);
        let mut first = None;
        let mut selected = None;
        for (slot, &index) in self.visible_hosts.iter().enumerate() {
            let host = &self.hosts[index];
            let name = host.profile.name.replace(['\t', '\r', '\n'], " ");
            let kind = if host.source.is_none() {
                "found"
            } else if host.uses_beam_connect() {
                "internet"
            } else {
                "paired"
            };
            let address = host
                .profile
                .routes
                .first()
                .map_or("", |(address, _)| address)
                .replace(['\t', '\r', '\n'], " ");
            let id = host.profile.id.replace(['\t', '\r', '\n'], " ");
            let control = cards::Card::in_projection(slot, self.grid_cards).control;
            let Some(card) = cards::append(
                window,
                control,
                &format!("{name}\t{address}\t{kind}\t{id}\t{:02}", slot + 1),
                Some(index),
            ) else {
                break;
            };
            first.get_or_insert(card);
            if preferred == Some(index) {
                selected = Some(card);
            }
        }
        if self.grid_cards
            && combo(window, HOST, LB_GETCOUNT, 0, 0) > combo(window, HOST_RIGHT, LB_GETCOUNT, 0, 0)
        {
            cards::append(window, HOST_RIGHT, "", None);
        }
        if let Some(card) = selected.or(first) {
            card.select(window, focus);
        }
        cards::update_scrollbars(window, self.grid_cards);
        self.update_account_button(window);
        label(
            window,
            COMPUTERS_LABEL,
            &format!("Компьютеры\t/ {:02}", self.visible_hosts.len()),
        );
    }

    fn open(&mut self, window: HWND) {
        if let Some(path) = open_file(window) {
            self.imported = Some(
                if path
                    .extension()
                    .is_some_and(|ext| ext.eq_ignore_ascii_case("ini"))
                {
                    Source::Qt(Some(path))
                } else {
                    Source::Protected(path)
                },
            );
            self.load_hosts(window);
        }
    }

    fn pair(&mut self, window: HWND, found: Option<(&str, &str)>) {
        self.pair_on_route(window, found, None);
    }

    fn pair_on_route(
        &mut self,
        window: HWND,
        found: Option<(&str, &str)>,
        saved_target: Option<Target>,
    ) {
        let Some(SignIn {
            credentials,
            target,
        }) = get_credentials(window, found)
        else {
            return;
        };
        if let Some(target) = target.or(saved_target) {
            let mut tunnel = self.tunnel.take();
            self.start_job(
                window,
                "Подключаем Beam Connect. Подтвердите запрос Windows…",
                move || {
                    let result = (|| {
                        beam_connect::switch(&target, &mut tunnel)?;
                        let runtime = connection_runtime()?;
                        let address = runtime.block_on(beam_connect::wait(
                            tunnel.as_ref().expect("active tunnel"),
                        ))?;
                        pair_and_save(
                            Credentials {
                                address,
                                ..credentials
                            },
                            Some(target),
                        )
                    })();
                    Job::PairedThroughTunnel(result, tunnel)
                },
            );
            return;
        }
        self.start_job(
            window,
            "Сопряжение с компьютером…",
            move || Job::Paired(pair_and_save(credentials, None)),
        );
    }

    fn sign_out(&mut self, window: HWND, host: &Host) {
        let Some(source) = host.source.clone() else {
            return;
        };
        let question = format!(
            "Выйти из учётной записи на компьютере «{}»?",
            host.profile.name
        );
        if unsafe {
            MessageBoxW(
                window,
                wide(&question).as_ptr(),
                wide("Выход из учётной записи").as_ptr(),
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2,
            )
        } != IDYES
        {
            return;
        }
        let profile = host.profile.clone();
        let online = !monitor::offline(&profile.id)
            && host
                .connect_target()
                .is_none_or(|target| self.tunnel_ready(&target));
        self.start_job(
            window,
            "Выходим из учётной записи…",
            move || Job::SignedOut(sign_out_host(profile, source, online)),
        );
    }

    fn clear_screens(&mut self, window: HWND) {
        self.screens = Arc::default();
        self.can_control = None;
        label(window, IDOK, "Подключиться");
        self.update_session_controls(window);
        enable(window, IDOK, false);
        theme::set_active(window, IDOK, false);
        self.update_account_button(window);
    }

    fn update_account_button(&self, window: HWND) {
        let available = self.page == scenes::Page::Hosts
            && self
                .selected_host(window)
                .is_some_and(|host| host.source.is_some());
        show(window, ACCOUNT_SIGN_OUT, available);
        enable(
            window,
            ACCOUNT_SIGN_OUT,
            available && self.pending.is_none(),
        );
    }

    fn selected_host(&self, window: HWND) -> Option<&Host> {
        self.host_at(window, cards::selected(window)?)
    }

    fn host_at(&self, window: HWND, card: cards::Card) -> Option<&Host> {
        self.hosts.get(card.host_index(window)?)
    }

    fn selection(&self, window: HWND) -> Option<(String, Option<Source>)> {
        self.selected_host(window)
            .map(|host| (host.profile.id.clone(), host.source.clone()))
    }

    fn lookup(&mut self, window: HWND, intent: ScreenIntent) {
        self.clear_screens(window);
        let Some(host) = self.selected_host(window) else {
            return;
        };
        let id = host.profile.id.clone();
        let name = host.profile.name.clone();
        if intent != ScreenIntent::Load && (host.source.is_none() || monitor::needs_sign_in(&id)) {
            let address = host.address();
            self.pair_on_route(window, Some((&address, &id)), host.connect_target());
            return;
        }
        let Some(source) = host.source.clone() else {
            return;
        };
        let target = host
            .connect_target()
            .filter(|target| !self.tunnel_ready(target));
        if target.is_some() && intent == ScreenIntent::Load {
            enable(window, IDOK, true);
            status(
                window,
                "Подключите Beam Connect, чтобы получить список экранов.",
            );
            return;
        }
        let stage = if target.is_some() {
            "Восстанавливаем Beam Connect…"
        } else {
            "Получаем список экранов…"
        };
        if let Some(target) = target {
            let mut tunnel = self.tunnel.take();
            self.start_job(window, stage, move || {
                let result = (|| {
                    beam_connect::switch(&target, &mut tunnel)?;
                    let tunnel = tunnel
                        .as_ref()
                        .ok_or_else(|| Error::other("Beam Connect недоступен"))?;
                    connection_runtime()?.block_on(beam_connect::wait(tunnel))?;
                    fetch_screens(&source, &id)
                })();
                Job::LoadedThroughTunnel(result, tunnel, intent)
            });
        } else {
            self.start_job(window, stage, move || {
                Job::Screens(fetch_screens(&source, &id), intent)
            });
        }
        if self.pending.is_some() {
            label(window, DISPLAY_TITLE, &name);
            if intent == ScreenIntent::Choose {
                self.open_picker(window);
                status(window, stage);
            } else if intent == ScreenIntent::Connect {
                self.set_loading(window, &name, stage, "");
            }
        }
    }

    fn card_command(&mut self, window: HWND, card: cards::Card, command: LPARAM) {
        const CONNECT: u32 = 1;
        const CHOOSE: u32 = 2;
        const CHECK: u32 = 3;
        const DETAILS: u32 = 4;
        const SIGN_OUT: u32 = 5;
        let Some(host) = self.host_at(window, card) else {
            return;
        };
        let action = if command == cards::PRIMARY {
            CHOOSE
        } else if command == cards::MORE {
            let Some(menu) = menus::Menu::new() else {
                return;
            };
            let Some(anchor) =
                cards::menu_anchor(unsafe { GetDlgItem(window, card.control) }, card.row)
            else {
                return;
            };
            let status = monitor::snapshot(&host.profile.id, |snapshot| match snapshot {
                Some(monitor::Status::Online(_)) => "В сети",
                Some(monitor::Status::NeedsSignIn) => "Нужен вход",
                Some(monitor::Status::Unreachable) => "Не в сети",
                None if host.source.is_none() => "Нужен вход",
                None => "Проверка…",
            });
            menu.heading(&format!("Статус ПК: {status}"));
            if host.source.is_none() || monitor::needs_sign_in(&host.profile.id) {
                menu.item(CONNECT, "Войти", false);
            } else {
                menu.item(CHOOSE, "Экраны сервера", false);
                menu.item(CONNECT, "Подключиться к основному экрану", false);
                if !host.uses_beam_connect() {
                    menu.item(CHECK, "Проверить доступность", false);
                }
            }
            if host.source.is_some() {
                menu.item(SIGN_OUT, "Выйти из учётной записи", false);
            }
            menu.separator();
            menu.item(DETAILS, "Сведения о компьютере", false);
            menu.show(window, anchor)
        } else {
            return;
        };
        if action == SIGN_OUT {
            let host = host.clone();
            self.sign_out(window, &host);
            return;
        }
        if action == DETAILS {
            let address = host.address();
            let detail = match host
                .profile
                .beam_id
                .as_deref()
                .filter(|id| BeamId::parse(id).is_some())
            {
                Some(id) => format!("Адрес  {address}\nBeam ID  {id}"),
                None => format!("Адрес  {address}"),
            };
            unsafe {
                MessageBoxW(
                    window,
                    wide(&detail).as_ptr(),
                    wide(&host.profile.name).as_ptr(),
                    MB_OK | MB_ICONINFORMATION,
                )
            };
            return;
        }
        if !matches!(action, CONNECT | CHOOSE | CHECK) {
            return;
        }
        if cards::selected(window) != Some(card) {
            card.select(window, true);
            self.clear_screens(window);
        }
        match action {
            CONNECT => self.connect(window),
            CHOOSE => self.open_screens(window),
            CHECK => self.lookup(window, ScreenIntent::Load),
            _ => unreachable!(),
        }
    }

    fn open_screens(&mut self, window: HWND) {
        self.lookup(window, ScreenIntent::Choose);
    }

    fn open_picker(&mut self, window: HWND) {
        scenes::set_apps(
            window,
            self.screens.clone(),
            self.saved_preferences.requested_mode(),
        );
        self.set_page(window, scenes::Page::Screens);
        scenes::focus_first(window);
    }

    fn connect(&mut self, window: HWND) {
        if self.screens.is_empty()
            || self
                .selected_host(window)
                .and_then(Host::connect_target)
                .is_some_and(|target| !self.tunnel_ready(&target))
        {
            self.lookup(window, ScreenIntent::Connect);
            return;
        }
        let primary = self
            .screens
            .iter()
            .position(|app| app.is_physical_display() && app.primary != 0)
            .or_else(|| self.screens.iter().position(App::is_physical_display))
            .unwrap_or(0);
        self.start_screen(window, primary);
    }

    fn start_screen(&mut self, window: HWND, index: usize) {
        let Some(host) = self.selected_host(window) else {
            return;
        };
        let (Some(source), Some(app)) = (host.source.clone(), self.screens.get(index)) else {
            return;
        };
        let title = format!("Подключение · {}", scenes::screen_title(app));
        let id = host.profile.id.clone();
        let screen = app.id;
        let mut settings = self.saved_preferences;
        settings.view_only |= self.can_control != Some(true);
        let progress = Arc::new(AtomicU8::new(Stage::Prepare as u8));
        let viewer_progress = progress.clone();
        let previous = if self.page == scenes::Page::Screens {
            scenes::Page::Screens
        } else {
            scenes::Page::Hosts
        };
        self.start_job(window, "Открываем сеанс…", move || {
            Job::Session(run_viewer(&source, &id, screen, settings, viewer_progress))
        });
        if self.pending.is_some() {
            self.launch = Some(SessionLaunch {
                title: title.clone(),
                progress,
                previous,
                hidden: false,
            });
            self.set_loading(
                window,
                &title,
                Stage::Prepare.title(),
                "Ctrl+Alt+Shift+Q — завершить сеанс",
            );
        } else if self.page == scenes::Page::Loading {
            self.open_picker(window);
        }
    }

    fn tunnel_ready(&self, target: &Target) -> bool {
        self.tunnel
            .as_ref()
            .is_some_and(|tunnel| tunnel.connects(target))
    }

    fn disconnect_tunnel(&mut self, window: HWND) {
        let Some(tunnel) = self.tunnel.take() else {
            return;
        };
        self.start_job(window, "Отключаем Beam Connect…", move || {
            let result = tunnel.stop().map_err(Into::into);
            let active = result.is_err().then_some(tunnel);
            Job::TunnelStopped(result, active)
        });
    }

    fn store_preferences(&mut self, settings: preferences::Settings) {
        if settings != self.saved_preferences {
            self.saved_preferences = settings;
            if let Err(error) = preferences::save(settings) {
                eprintln!("Не удалось сохранить параметры сеанса: {error}");
            }
        }
    }

    fn edit_preferences(&mut self, window: HWND) {
        if let Some(settings) = get_preferences(window, self.saved_preferences) {
            let appearance_changed = settings.appearance != self.saved_preferences.appearance;
            let changed = settings.update_autocheck != self.saved_preferences.update_autocheck
                || settings.update_autoinstall != self.saved_preferences.update_autoinstall;
            self.store_preferences(settings);
            self.update_session_controls(window);
            if appearance_changed {
                theme::select(settings.appearance);
                self.resize(window, layout::REFLOW, 0);
                theme::refresh(window);
            }
            if changed
                && settings.update_autocheck
                && settings.update_autoinstall
                && self
                    .update_offer
                    .as_ref()
                    .is_some_and(|release| release.combined)
            {
                let release = self.update_offer.take().expect("combined update available");
                self.offer_update(window, release, false);
                return;
            }
            if changed && self.update_check.is_none() {
                self.update_attempt = None;
                self.schedule_update(window, 1000);
            }
        }
    }

    fn toggle_audio(&mut self, window: HWND) {
        self.store_preferences(self.saved_preferences.toggle_audio());
        self.update_session_controls(window);
    }

    fn edit_quick_quality(&mut self, window: HWND) {
        match preferences::quick_quality(window, self.saved_preferences) {
            Some(preferences::QualityChoice::Changed(settings)) => {
                self.store_preferences(settings);
                self.update_session_controls(window);
            }
            Some(preferences::QualityChoice::Advanced(settings)) => {
                self.store_preferences(settings);
                self.update_session_controls(window);
                self.edit_preferences(window);
            }
            None => {}
        }
    }

    fn toggle_fullscreen(&mut self, window: HWND) {
        let mut settings = self.saved_preferences;
        settings.fullscreen = !settings.fullscreen;
        self.store_preferences(settings);
        self.update_session_controls(window);
    }

    fn toggle_view_only(&mut self, window: HWND) {
        let mut settings = self.saved_preferences;
        settings.view_only = !settings.view_only;
        self.store_preferences(settings);
        self.update_session_controls(window);
    }

    fn select_mode(&mut self, window: HWND, full: bool) {
        let mut settings = self.saved_preferences;
        if settings.full_capture() == full {
            return;
        }
        settings.switch_mode();
        self.store_preferences(settings);
        self.update_session_controls(window);
    }

    fn toggle_pip(&mut self, window: HWND) {
        let mut settings = self.saved_preferences;
        settings.pip = !settings.pip;
        self.store_preferences(settings);
        self.update_session_controls(window);
    }

    fn update_session_controls(&self, window: HWND) {
        let settings = self.saved_preferences;
        label(window, QUALITY, &settings.summary());
        if self.page == scenes::Page::Screens {
            scenes::set_request(window, settings.requested_mode());
        }
        theme::set_active(window, FULLSCREEN, settings.fullscreen);
        theme::set_active(window, PIP, settings.pip);
        theme::set_active(window, FULL_MODE, settings.full_capture());
        theme::set_active(window, WORK_MODE, !settings.full_capture());
        theme::set_active(
            window,
            VIEW_ONLY,
            settings.view_only || self.can_control == Some(false),
        );
        enable(window, VIEW_ONLY, self.can_control != Some(false));
        theme::set_active(window, AUDIO, settings.audio());
    }

    fn close(&mut self, window: HWND) {
        self.monitor.reset();
        unsafe {
            KillTimer(window, JOB_TIMER);
            KillTimer(window, SEARCH_TIMER);
            KillTimer(window, DISCOVERY_TIMER);
            KillTimer(window, UPDATE_TIMER);
            KillTimer(window, MONITOR_TIMER);
            EndDialog(window, 0);
        }
    }

    fn update(&mut self, window: HWND) {
        if let Some(installer) = self.installer.take() {
            self.start_job(
                window,
                "Проверяем скачанный установщик…",
                move || {
                    let result = installer.launch();
                    Job::UpdateLaunched(installer, result)
                },
            );
        } else if let Some(release) = self.update_offer.take() {
            self.offer_update(window, release, true);
        } else {
            self.begin_update_check(window, true);
        }
    }

    fn schedule_update(&self, window: HWND, interval: u32) {
        unsafe { KillTimer(window, UPDATE_TIMER) };
        if self.saved_preferences.update_autocheck {
            unsafe { SetTimer(window, UPDATE_TIMER, interval, None) };
        }
    }

    fn begin_update_check(&mut self, window: HWND, manual: bool) {
        self.update_manual |= manual;
        if manual {
            status(window, "Проверяем обновления Beam…");
        }
        if self.update_check.is_some() {
            return;
        }
        if unsafe { SetTimer(window, UPDATE_TIMER, 250, None) } == 0 {
            self.update_manual = false;
            if manual {
                status(window, "Не удалось запустить проверку обновлений.");
            }
            return;
        }
        self.update_attempt = Some(Instant::now());
        let (send, receive) = mpsc::channel();
        match thread::Builder::new()
            .name("Beam update check".into())
            .spawn(move || {
                let result = updates::check();
                if matches!(&result, Ok(None)) {
                    updates::mark_checked();
                }
                let _ = send.send(result);
            }) {
            Ok(_) => self.update_check = Some(receive),
            Err(error) => {
                self.update_manual = false;
                self.schedule_update(window, UPDATE_INTERVAL);
                if manual {
                    status(
                        window,
                        &format!("Не удалось начать проверку обновлений. {error}"),
                    );
                }
            }
        }
    }

    fn poll_updates(&mut self, window: HWND) {
        if self.pending.is_some() {
            unsafe { SetTimer(window, UPDATE_TIMER, UPDATE_INTERVAL, None) };
            return;
        }
        let Some(receiver) = &self.update_check else {
            if self.saved_preferences.update_autocheck
                && self.installer.is_none()
                && self.update_offer.is_none()
                && self
                    .update_attempt
                    .is_none_or(|attempt| attempt.elapsed() >= Duration::from_secs(3600))
                && updates::check_due()
            {
                self.begin_update_check(window, false);
            } else {
                self.schedule_update(window, UPDATE_INTERVAL);
            }
            return;
        };
        let result = receiver.try_recv();
        if matches!(result, Err(TryRecvError::Empty)) {
            return;
        }
        self.update_check = None;
        let manual = std::mem::take(&mut self.update_manual);
        self.schedule_update(window, UPDATE_INTERVAL);
        if !manual && !self.saved_preferences.update_autocheck {
            return;
        }
        match result {
            Ok(Ok(Some(release))) => self.offer_update(window, release, manual),
            Ok(Ok(None)) if manual => status(window, "Подходящих обновлений Beam нет."),
            Ok(Err(error)) if manual => {
                status(window, &format!("Не удалось проверить обновления. {error}"))
            }
            Err(_) if manual => status(window, "Не удалось завершить проверку обновлений."),
            _ => (),
        }
    }

    fn offer_update(&mut self, window: HWND, release: updates::Release, manual: bool) {
        let package = if release.combined {
            "клиент и сервер Beam"
        } else {
            "клиент Beam"
        };
        let install = if manual {
            let question = format!(
                "Доступно обновление {}. Скачать и запустить установщик, чтобы обновить {package}?",
                release.version
            );
            unsafe {
                MessageBoxW(
                    window,
                    wide(&question).as_ptr(),
                    wide("Обновление Beam").as_ptr(),
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2,
                ) == IDYES
            }
        } else {
            release.combined && self.saved_preferences.update_autoinstall
        };
        if install {
            label(window, UPDATES, "Обновления…");
            self.start_job(
                window,
                "Скачиваем установщик Beam…",
                move || Job::UpdateDownloaded(updates::download(release)),
            );
        } else {
            status(
                window,
                &format!("Доступно обновление Beam {}.", release.version),
            );
            label(window, UPDATES, "Установить…");
            self.update_offer = Some(release);
        }
    }

    fn start_job(&mut self, window: HWND, label: &str, job: impl FnOnce() -> Job + Send + 'static) {
        if unsafe { SetTimer(window, JOB_TIMER, 80, None) } == 0 {
            status(window, "Не удалось запустить фоновую задачу Windows.");
            return;
        }
        self.monitor.cancel();
        let (send, receive) = mpsc::channel();
        if let Err(error) = thread::Builder::new()
            .name("Beam connection".into())
            .spawn(move || {
                let _ = send.send(job());
            })
        {
            unsafe { KillTimer(window, JOB_TIMER) };
            status(window, &format!("Не удалось начать подключение. {error}"));
            return;
        }
        self.pending = Some(receive);
        for id in [
            HOST,
            HOST_RIGHT,
            GRID_TOGGLE,
            LIST_TOGGLE,
            SEARCH_DISCOVER,
            OFFLINE_TOGGLE,
            ACCOUNT_SIGN_OUT,
            OPEN,
            REFRESH,
            ADD,
            IDOK,
            SEARCH,
            SETTINGS,
            QUALITY,
            AUDIO,
            FULLSCREEN,
            VIEW_ONLY,
            WORK_MODE,
            FULL_MODE,
            PIP,
            CONNECT_STOP,
            UPDATES,
        ] {
            enable(window, id, false);
        }
        status(window, label);
    }

    fn poll(&mut self, window: HWND) {
        self.refresh_loading(window);
        let Some(receiver) = &self.pending else {
            return;
        };
        let result = receiver.try_recv();
        if matches!(result, Err(TryRecvError::Empty)) {
            return;
        }
        self.pending = None;
        unsafe { KillTimer(window, JOB_TIMER) };
        if self.update_check.is_some() {
            unsafe { SetTimer(window, UPDATE_TIMER, 250, None) };
        }
        for id in [
            HOST,
            HOST_RIGHT,
            GRID_TOGGLE,
            LIST_TOGGLE,
            SEARCH_DISCOVER,
            OFFLINE_TOGGLE,
            ACCOUNT_SIGN_OUT,
            OPEN,
            REFRESH,
            ADD,
            SEARCH,
            SETTINGS,
            QUALITY,
            AUDIO,
            FULLSCREEN,
            WORK_MODE,
            FULL_MODE,
            PIP,
            UPDATES,
        ] {
            enable(window, id, true);
        }
        let result = match result {
            Ok(Job::PairedThroughTunnel(result, tunnel)) => {
                self.tunnel = tunnel;
                Ok(Job::Paired(result))
            }
            Ok(Job::LoadedThroughTunnel(result, tunnel, intent)) => {
                self.tunnel = tunnel;
                Ok(Job::Screens(result, intent))
            }
            Ok(Job::TunnelStopped(result, tunnel)) => {
                self.tunnel = tunnel;
                self.monitor.reset();
                cards::repaint(window);
                enable(window, CONNECT_STOP, self.tunnel.is_some());
                match result {
                    Ok(()) => {
                        if self
                            .selected_host(window)
                            .is_some_and(Host::uses_beam_connect)
                        {
                            self.lookup(window, ScreenIntent::Load);
                        }
                        status(window, "Beam Connect отключён.");
                    }
                    Err(error) => status(window, &error.to_string()),
                }
                return;
            }
            other => other,
        };
        enable(
            window,
            CONNECT_STOP,
            self.tunnel.as_ref().is_some_and(Tunnel::running),
        );
        let mut next = ScreenIntent::Load;
        match result {
            Ok(Job::Screens(
                Ok(Desktop {
                    screens,
                    can_control,
                }),
                intent,
            )) => {
                next = intent;
                label(window, IDOK, "Подключиться");
                self.can_control = Some(can_control);
                self.screens = screens;
                if self.screens.is_empty() {
                    if self.page == scenes::Page::Loading {
                        self.set_page(window, scenes::Page::Hosts);
                    }
                    status(window, "Сервер не предоставил доступных экранов.");
                } else {
                    status(window, "");
                }
            }
            Ok(Job::Session(result)) => {
                let launch = self.launch.take();
                let previous = launch
                    .as_ref()
                    .map_or(scenes::Page::Screens, |launch| launch.previous);
                if (previous == scenes::Page::Screens || result.is_err())
                    && !self.screens.is_empty()
                {
                    self.open_picker(window);
                } else {
                    self.set_page(window, scenes::Page::Hosts);
                }
                if launch.is_some_and(|launch| launch.hidden) {
                    unsafe { ShowWindow(window, SW_SHOW) };
                }
                match result {
                    Ok(()) => status(window, ""),
                    Err(error) => status(window, &format!("Не удалось открыть сеанс. {error}")),
                }
            }
            Ok(Job::UpdateDownloaded(Ok(installer))) => {
                self.installer = Some(installer);
                self.update(window);
                return;
            }
            Ok(Job::UpdateLaunched(_, Ok(()))) => {
                self.close(window);
                return;
            }
            Ok(Job::UpdateLaunched(installer, Err(error))) => {
                self.installer = Some(installer);
                label(window, UPDATES, "Запустить установщик");
                status(window, &error.to_string());
            }
            Ok(Job::UpdateDownloaded(Err(error))) => status(window, &error.to_string()),
            Ok(Job::Paired(Ok(id))) => {
                self.imported = None;
                monitor::invalidate(&id);
                label(window, SEARCH, "");
                self.select_hosts(window, Some(&id));
                return;
            }
            Ok(Job::SignedOut(Ok((id, revoked)))) => {
                monitor::invalidate(&id);
                self.select_hosts(window, Some(&id));
                status(
                    window,
                    if revoked {
                        "Вы вышли из учётной записи. Можно войти под другой."
                    } else {
                        "Вход на этом ПК удалён. Сервер не подтвердил отзыв сопряжения."
                    },
                );
                return;
            }
            Ok(Job::SignedOut(Err(error))) => status(window, &format!("Не удалось выйти. {error}")),
            Ok(Job::Screens(Err(error), _) | Job::Paired(Err(error))) => {
                if self.page == scenes::Page::Loading {
                    self.set_page(window, scenes::Page::Hosts);
                }
                status(window, &error.to_string())
            }
            Ok(
                Job::LoadedThroughTunnel(..)
                | Job::PairedThroughTunnel(..)
                | Job::TunnelStopped(..),
            ) => {
                unreachable!()
            }
            Err(_) => {
                if self.launch.take().is_some_and(|launch| launch.hidden) {
                    unsafe { ShowWindow(window, SW_SHOW) };
                }
                if self.page == scenes::Page::Loading {
                    self.set_page(window, scenes::Page::Hosts);
                }
                status(window, "Фоновая задача завершилась с ошибкой.");
            }
        }
        theme::set_active(window, IDOK, !self.screens.is_empty());
        enable(
            window,
            IDOK,
            !self.screens.is_empty()
                || self
                    .selected_host(window)
                    .is_some_and(|host| host.source.is_none() || host.uses_beam_connect()),
        );
        self.update_session_controls(window);
        cards::repaint(window);
        if !self.screens.is_empty() {
            match next {
                ScreenIntent::Load => {}
                ScreenIntent::Choose if self.page == scenes::Page::Screens => {
                    self.open_picker(window)
                }
                ScreenIntent::Choose => {}
                ScreenIntent::Connect => self.connect(window),
            }
        }
    }
}

fn show(window: HWND, id: i32, visible: bool) {
    let control = unsafe { GetDlgItem(window, id) };
    let shown = unsafe { GetWindowLongW(control, GWL_STYLE) as u32 & WS_VISIBLE != 0 };
    if visible != shown {
        unsafe { ShowWindow(control, if visible { SW_SHOWNA } else { SW_HIDE }) };
    }
}

pub(crate) fn client_directory() -> Result<PathBuf> {
    let local = env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .filter(|path| path.is_absolute())
        .ok_or_else(|| Error::other("Windows не предоставила папку профиля пользователя"))?;
    Ok(local.join("Beam").join("RustClient"))
}

fn profile_directory() -> Result<PathBuf> {
    Ok(client_directory()?.join("Hosts"))
}

fn load_profiles(imported: Option<&Source>) -> (Vec<Host>, Option<String>) {
    let mut sources = Vec::new();
    let mut issue = None;
    match profile_directory().and_then(|path| Ok(fs::read_dir(path)?)) {
        Ok(entries) => {
            let mut paths: Vec<_> = entries
                .filter_map(std::result::Result::ok)
                .filter(|entry| {
                    entry
                        .path()
                        .extension()
                        .is_some_and(|ext| ext.eq_ignore_ascii_case("beamprofile"))
                })
                .map(|entry| {
                    (
                        entry.metadata().and_then(|meta| meta.modified()).ok(),
                        entry.path(),
                    )
                })
                .collect();
            paths.sort_unstable_by(|left, right| right.cmp(left));
            let (current, older): (Vec<_>, Vec<_>) = paths.into_iter().partition(|(_, path)| {
                path.file_name()
                    .and_then(|name| name.to_str())
                    .is_some_and(|name| name.starts_with("host-"))
            });
            sources.extend(current.into_iter().map(|(_, path)| Source::Protected(path)));
            sources.extend(imported.cloned());
            sources.extend(older.into_iter().map(|(_, path)| Source::Protected(path)));
        }
        Err(error) if !is_missing(error.as_ref()) => issue = Some(error.to_string()),
        Err(_) => {}
    }
    if let Some(imported) = imported
        && !sources.contains(imported)
    {
        sources.push(imported.clone());
    }
    sources.push(Source::Qt(crate::profiles::portable_ini()));

    let mut hosts = Vec::<Host>::new();
    for source in sources {
        match source.profiles() {
            Ok(profiles) => {
                for profile in profiles {
                    if (profile.server_pin.is_some() || matches!(source, Source::Protected(_)))
                        && !hosts.iter().any(|host| host.profile.id == profile.id)
                    {
                        let paired = profile.server_pin.is_some();
                        hosts.push(Host {
                            profile,
                            source: paired.then(|| source.clone()),
                        });
                    }
                }
            }
            Err(error) if !is_missing(error.as_ref()) => issue = Some(error.to_string()),
            Err(_) => {}
        }
    }
    (
        hosts,
        issue.map(|error| format!("Не удалось прочитать профиль. {error}")),
    )
}

fn is_missing(error: &(dyn std::error::Error + 'static)) -> bool {
    error
        .downcast_ref::<Error>()
        .is_some_and(|error| error.kind() == ErrorKind::NotFound)
}

fn connection_runtime() -> io::Result<tokio::runtime::Runtime> {
    tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
}

fn managed_profile_path(directory: &Path, id: &str) -> PathBuf {
    let digest = ring::digest::digest(&ring::digest::SHA256, id.as_bytes());
    directory.join(format!(
        "host-{}.beamprofile",
        crate::enroll::hex(digest.as_ref())
    ))
}

fn sign_out_host(
    profile: profiles::Profile,
    source: Source,
    online: bool,
) -> Result<(String, bool)> {
    let id = profile.id.clone();
    let directory = profile_directory()?;
    fs::create_dir_all(&directory)?;
    let old_pairing = online.then(|| source.borrowed().load(&id).ok()).flatten();
    let path = managed_profile_path(&directory, &id);
    native_profile::remember_signed_out(&path, profile)?;
    for entry in fs::read_dir(&directory).into_iter().flatten().flatten() {
        let old = entry.path();
        if old != path
            && old
                .extension()
                .is_some_and(|ext| ext.eq_ignore_ascii_case("beamprofile"))
            && native_profile::inspect(&old).is_ok_and(|profile| profile.id == id)
        {
            if let Err(error) = fs::remove_file(old) {
                eprintln!("Не удалось удалить прежний локальный профиль Beam: {error}");
            }
        }
    }
    let confirmed = old_pairing.is_some_and(|connection| {
        connection_runtime().is_ok_and(|runtime| {
            runtime.block_on(async {
                tokio::time::timeout(Duration::from_secs(2), async {
                    let host = crate::verify_profile(&connection).await?;
                    let (stream, _) = crate::connect_paired(&host.route, &host.connector).await?;
                    let reply = crate::request_xml(
                        stream,
                        &host.route,
                        "/beam/logout",
                        beam_protocol::MAX_STATUS_BYTES,
                    )
                    .await?;
                    beam_protocol::read_status(std::str::from_utf8(&reply)?)
                })
                .await
                .is_ok_and(|result| result.is_ok())
            })
        })
    });
    Ok((id, confirmed))
}

fn pair_and_save(credentials: Credentials, target: Option<Target>) -> Result<String> {
    let directory = profile_directory()?;
    fs::create_dir_all(&directory)?;
    let connection = connection_runtime()?.block_on(enroll::pair(
        &credentials.address,
        &credentials.user,
        &credentials.password,
        credentials.expected_host.as_deref(),
    ))?;
    let id = connection.host.id.clone();
    save_paired_in(&directory, connection, target)?;
    Ok(id)
}

#[cfg(feature = "native-ui")]
fn save_paired(connection: profiles::SavedConnection, target: Option<Target>) -> Result<PathBuf> {
    let directory = profile_directory()?;
    fs::create_dir_all(&directory)?;
    save_paired_in(&directory, connection, target)
}

fn save_paired_in(
    directory: &Path,
    mut connection: profiles::SavedConnection,
    target: Option<Target>,
) -> Result<PathBuf> {
    match target {
        Some(Target::Id(id)) => connection.host.beam_id = Some(id.display()),
        Some(Target::Invitation(invitation)) => connection.host.beam_invitation = Some(invitation),
        None => (),
    }
    let id = connection.host.id.clone();
    let path = managed_profile_path(directory, &id);
    native_profile::save_pairing(&path, connection, true)?;
    Ok(path)
}

fn fetch_screens(source: &Source, id: &str) -> Result<Desktop> {
    connection_runtime()?.block_on(async {
        let host = probe_saved(id, source.borrowed()).await?;
        if host.info.beam_server != Some(1) || host.info.discovery_only == Some(1) {
            return Err(
                Error::other("Для просмотра нужен Beam Server с поддержкой трансляции.").into(),
            );
        }
        let mut screens = host
            .apps()
            .await?
            .into_iter()
            .filter(App::is_display)
            .collect::<Vec<_>>();
        screens.sort_by_key(|app| (app.virtual_display, app.number.unwrap_or(u32::MAX)));
        Ok(Desktop {
            screens: screens.into(),
            can_control: host.info.allows_desktop_control(),
        })
    })
}

fn run_viewer(
    source: &Source,
    host: &str,
    screen: i32,
    settings: preferences::Settings,
    progress: Arc<AtomicU8>,
) -> Result<()> {
    run_viewer_with(source, host, screen, settings, false, |stage| {
        progress.store(stage as u8, Ordering::Release);
        true
    })
}

fn run_viewer_with(
    source: &Source,
    host: &str,
    screen: i32,
    settings: preferences::Settings,
    exclusive: bool,
    mut on_stage: impl FnMut(Stage) -> bool,
) -> Result<()> {
    use std::io::Write;
    // Keep a single Moonlight session per process. The same executable enters
    // its existing CLI path so the launcher remains responsive during a stream.
    let mut command = Command::new(env::current_exe()?);
    command
        .arg("view")
        .arg(host)
        .arg(screen.to_string())
        .env(launch_progress::ENV, "1");
    source.append_args(&mut command);
    settings.append_args(&mut command);
    if exclusive {
        if settings.manual_bitrate() {
            command.arg("--manual-bitrate");
        }
        command
            .env(launch_progress::EXCLUSIVE_WINDOW_ENV, "1")
            .env(
                crate::session::OVERLAY_PROFILE_ENV,
                if settings.full_capture() { "full-capture" } else { "desktop" },
            );
    } else {
        command.env_remove(launch_progress::EXCLUSIVE_WINDOW_ENV);
    }
    let mut child = command
        .stdin(if exclusive {
            Stdio::piped()
        } else {
            Stdio::null()
        })
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .creation_flags(CREATE_NO_WINDOW)
        .spawn()?;
    let mut last_error = String::new();
    let mut replies = child.stdin.take();
    if let Some(mut pipe) = child.stderr.take() {
        let mut line = Vec::with_capacity(1024);
        let mut chunk = [0; 4096];
        let mut consume = |line: &[u8]| {
            if let Some(stage) = launch_progress::parse(line) {
                let accepted = on_stage(stage);
                if stage == Stage::Showing
                    && let Some(reply) = replies.as_mut()
                {
                    let _ = reply.write_all(&[u8::from(accepted)]);
                }
                return;
            }
            let trimmed = String::from_utf8_lossy(line);
            if !trimmed.trim().is_empty() {
                last_error = trimmed.trim().chars().take(320).collect();
            }
        };
        loop {
            let count = match pipe.read(&mut chunk) {
                Ok(count) => count,
                Err(error) if error.kind() == ErrorKind::Interrupted => continue,
                Err(error) => {
                    crate::diagnostics::failure(
                        "viewer_status_pipe",
                        error.raw_os_error(),
                        &error.to_string(),
                    );
                    break;
                }
            };
            if count == 0 {
                break;
            }
            for &byte in &chunk[..count] {
                if byte == b'\n' {
                    consume(&line);
                    line.clear();
                } else if line.len() < 1024 {
                    line.push(byte);
                }
            }
        }
        consume(&line);
    }
    drop(replies);
    let result = child.wait()?;
    if result.success() {
        return Ok(());
    }
    let message = if last_error.is_empty() {
        format!("Не удалось открыть сеанс Beam ({result}).")
    } else {
        last_error
    };
    crate::diagnostics::failure("viewer_process", result.code(), &message);
    Err(Error::other(message).into())
}

fn open_file(window: HWND) -> Option<PathBuf> {
    let filter = wide("Профили Beam\0*.beamprofile;Beam.ini\0Все файлы\0*.*\0");
    let mut file = vec![0_u16; 32_768];
    let mut dialog = OPENFILENAMEW {
        lStructSize: size_of::<OPENFILENAMEW>() as u32,
        hwndOwner: window,
        lpstrFilter: filter.as_ptr(),
        lpstrFile: file.as_mut_ptr(),
        nMaxFile: file.len() as u32,
        Flags: OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR,
        ..Default::default()
    };
    if unsafe { GetOpenFileNameW(&mut dialog) } == 0 {
        return None;
    }
    let end = file.iter().position(|&value| value == 0)?;
    Some(PathBuf::from(OsString::from_wide(&file[..end])))
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain([0]).collect()
}

fn status(window: HWND, message: &str) {
    label(window, STATUS, message);
    if !unsafe { GetDlgItem(window, PREFERENCE_BACK) }.is_null() {
        show(window, STATUS, !message.is_empty());
    }
    if !unsafe { GetDlgItem(window, SEARCH) }.is_null() {
        let control = unsafe { GetDlgItem(window, STATUS) };
        let currently_shown =
            unsafe { GetWindowLongW(control, GWL_STYLE) as u32 & WS_VISIBLE != 0 };
        let inside_loading = unsafe { IsWindowVisible(GetDlgItem(window, LOADING_VIEW)) } != 0;
        if !inside_loading && currently_shown == message.is_empty() {
            show(window, STATUS, !message.is_empty());
            unsafe { PostMessageW(window, layout::REFLOW, 0, 0) };
        }
    }
}

fn label(window: HWND, id: i32, message: &str) {
    let message = wide(message);
    unsafe {
        SetDlgItemTextW(window, id, message.as_ptr());
    }
}

fn enable(window: HWND, id: i32, enabled: bool) {
    unsafe {
        EnableWindow(GetDlgItem(window, id), i32::from(enabled));
    }
}

fn combo(window: HWND, id: i32, message: u32, wparam: usize, lparam: isize) -> isize {
    unsafe { SendDlgItemMessageW(window, id, message, wparam, lparam) }
}

fn add_combo(window: HWND, id: i32, label: &str) {
    let label = wide(label);
    combo(window, id, CB_ADDSTRING, 0, label.as_ptr() as isize);
}

struct Item {
    id: i32,
    class: u16,
    style: u32,
    rect: [u16; 4],
    label: &'static str,
}

const BUTTON: u16 = 0x0080;
const EDIT: u16 = 0x0081;
const STATIC: u16 = 0x0082;
const LISTBOX: u16 = 0x0083;
const COMBO: u16 = 0x0085;

impl Item {
    const fn label(id: i32, rect: [u16; 4], label: &'static str) -> Self {
        Self {
            id,
            class: STATIC,
            style: 0,
            rect,
            label,
        }
    }

    const fn heading(rect: [u16; 4], label: &'static str) -> Self {
        Self::tag(TITLE, rect, label)
    }

    const fn tag(id: i32, rect: [u16; 4], label: &'static str) -> Self {
        Self {
            id,
            class: STATIC,
            style: SS_OWNERDRAW,
            rect,
            label,
        }
    }

    const fn button(id: i32, rect: [u16; 4], label: &'static str) -> Self {
        Self {
            id,
            class: BUTTON,
            style: WS_TABSTOP | BS_OWNERDRAW as u32,
            rect,
            label,
        }
    }

    const fn field(id: i32, rect: [u16; 4], style: i32) -> Self {
        Self {
            id,
            class: EDIT,
            style: WS_TABSTOP | (ES_AUTOHSCROLL | style) as u32,
            rect,
            label: "",
        }
    }

    const fn dropdown(id: i32, rect: [u16; 4]) -> Self {
        Self {
            id,
            class: COMBO,
            style: WS_TABSTOP
                | WS_VSCROLL
                | (CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS) as u32,
            rect,
            label: "",
        }
    }
}

const MAIN_WIDTH: u16 = 460;
const MAIN_HEIGHT: u16 = 238;
const COMPUTERS_LABEL: i32 = 120;
const HOST_LIST: Item = Item {
    id: HOST,
    class: LISTBOX,
    style: WS_TABSTOP
        | WS_VSCROLL
        | (LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT) as u32,
    rect: [13, 75, 434, 95],
    label: "",
};

const MAIN_ITEMS: [Item; 30] = [
    Item::heading([10, 3, 89, 21], "Beam"),
    Item::button(DISPLAY_BACK, [0, 0, 1, 1], "Назад"),
    Item::tag(DISPLAY_TITLE, [0, 0, 1, 1], ""),
    Item {
        id: DISPLAY_AREA,
        class: STATIC,
        style: WS_CLIPCHILDREN | WS_VSCROLL,
        rect: [0, 0, 1, 1],
        label: "",
    },
    Item::tag(LOADING_VIEW, [0, 0, 1, 1], ""),
    Item {
        id: SEARCH_LABEL,
        class: STATIC,
        style: SS_OWNERDRAW | SS_NOTIFY,
        rect: [127, 8, 34, 12],
        label: "Поиск сервера или ID…",
    },
    Item::field(SEARCH, [161, 8, 128, 12], 0),
    Item::button(SEARCH_DISCOVER, [291, 5, 20, 18], "Поиск в LAN и VPN"),
    Item::button(REFRESH, [383, 5, 20, 18], "Обновить"),
    Item::button(ADD, [407, 5, 20, 18], "Добавить"),
    Item::button(SETTINGS, [431, 5, 20, 18], "Настройки"),
    Item::button(FULL_MODE, [10, 28, 62, 16], "Полный захват"),
    Item::button(WORK_MODE, [75, 28, 44, 16], "Рабочий"),
    Item::button(VIEW_ONLY, [126, 28, 65, 16], "Только просмотр"),
    Item::button(FULLSCREEN, [196, 28, 55, 16], "Во весь экран"),
    Item::button(AUDIO, [256, 28, 49, 16], "Звук"),
    Item::button(PIP, [310, 28, 48, 16], "BeamPiP"),
    Item::button(QUALITY, [366, 28, 85, 16], ""),
    Item::tag(COMPUTERS_LABEL, [13, 55, 302, 16], "Компьютеры"),
    Item::button(OFFLINE_TOGGLE, [320, 55, 60, 16], "Только в сети"),
    Item::button(ACCOUNT_SIGN_OUT, [260, 55, 57, 16], "Выйти"),
    Item::button(GRID_TOGGLE, [387, 55, 60, 16], "Сетка"),
    Item::button(LIST_TOGGLE, [387, 55, 60, 16], "Список"),
    HOST_LIST,
    Item {
        id: HOST_RIGHT,
        ..HOST_LIST
    },
    Item::label(STATUS, [13, 199, 434, 18], ""),
    Item::button(IDOK, [345, 177, 102, 16], "Подключиться"),
    Item::button(CONNECT_STOP, [305, 218, 142, 15], "Отключить Beam Connect"),
    Item::button(UPDATES, [123, 218, 99, 15], "Обновления…"),
    Item::tag(FOOTER, [13, 218, 434, 15], "PROJECT BEAM / DESKTOP"),
];
const IMPORT: Item = Item::button(OPEN, [13, 218, 105, 15], "Открыть профиль…");

const VIDEO_TAB: i32 = 132;
const OVERLAY_TAB: i32 = 133;
const APP_TAB: i32 = 134;
const RESOLUTION_LABEL: i32 = 135;
const FPS_LABEL: i32 = 136;
const BITRATE_LABEL: i32 = 137;
const CODEC_LABEL: i32 = 138;
const DECODER_LABEL: i32 = 139;
const OVERLAY_SCALE: i32 = 141;
const OVERLAY_SCALE_LABEL: i32 = 142;
const OVERLAY_OPACITY: i32 = 143;
const OVERLAY_OPACITY_LABEL: i32 = 144;
const BEAM_BUTTON_VISIBLE: i32 = 145;
const OVERLAY_RESET_POSITION: i32 = 146;
const AUDIO_LAYOUT: i32 = 147;
const AUDIO_LAYOUT_LABEL: i32 = 148;
const SOUND_TAB: i32 = 149;
const THEME_STYLE: i32 = 150;
const THEME_STYLE_LABEL: i32 = 151;
const COLOR_MODE: i32 = 152;
const COLOR_MODE_LABEL: i32 = 153;
const AUTO_DISCOVERY: i32 = 154;
const INPUT_TAB: i32 = 158;
const SESSION_TAB: i32 = 159;
const NETWORK_TAB: i32 = 160;
const PREFERENCE_TITLE: i32 = 161;
const PREFERENCE_DESCRIPTION: i32 = 162;
const PREFERENCE_VERSION: i32 = 163;
const PREFERENCE_BACK: i32 = 172;
const PREFERENCE_PROFILE: i32 = 173;
const PREFERENCE_SECTION: i32 = 174;
const DRAW_TAB: i32 = 184;
const DRAW_WIDTH_LABEL: i32 = 185;
const DRAW_WIDTH: i32 = 186;
const DRAW_LIFETIME_LABEL: i32 = 187;
const DRAW_LIFETIME: i32 = 188;
const DRAW_COLOR_LABEL: i32 = 189;
const DRAW_COLOR: i32 = 190;
const DRAW_OPACITY_LABEL: i32 = 191;
const DRAW_OPACITY: i32 = 192;
const DRAW_ERASER: i32 = 193;
const STRETCH: i32 = 194;
const PREFERENCE_WIDTH: u16 = 350;
const PREFERENCE_HEIGHT: u16 = 222;
const PREFERENCE_COMBOS: &[i32] = &[
    RESOLUTION,
    FRAMERATE,
    CODEC,
    DECODER,
    AUDIO_LAYOUT,
    DRAW_COLOR,
    THEME_STYLE,
    COLOR_MODE,
    PREFERENCE_SECTION,
];

struct PreferencePage {
    id: i32,
    title: &'static str,
    description: &'static str,
    controls: &'static [i32],
}

const PREFERENCE_PAGES: [PreferencePage; 8] = [
    PreferencePage {
        id: VIDEO_TAB,
        title: "Видео",
        description: "Разрешение, частота кадров и качество изображения",
        controls: &[
            RESOLUTION_LABEL,
            RESOLUTION,
            FPS_LABEL,
            FRAMERATE,
            BITRATE_LABEL,
            BITRATE,
            BITRATE_TRACK,
            CODEC_LABEL,
            CODEC,
            DECODER_LABEL,
            DECODER,
        ],
    },
    PreferencePage {
        id: SOUND_TAB,
        title: "Звук",
        description: "Каналы и воспроизведение звука",
        controls: &[AUDIO, AUDIO_LAYOUT_LABEL, AUDIO_LAYOUT],
    },
    PreferencePage {
        id: INPUT_TAB,
        title: "Управление",
        description: "Доступ к управлению удалённым компьютером",
        controls: &[VIEW_ONLY],
    },
    PreferencePage {
        id: SESSION_TAB,
        title: "Сеанс",
        description: "BeamPiP и отображение удалённого экрана",
        controls: &[PIP, FULLSCREEN, STRETCH],
    },
    PreferencePage {
        id: OVERLAY_TAB,
        title: "Оверлей",
        description: "Внешний вид и положение плавающей кнопки",
        controls: &[
            OVERLAY_SCALE_LABEL,
            OVERLAY_SCALE,
            SCALE_TRACK,
            OVERLAY_OPACITY_LABEL,
            OVERLAY_OPACITY,
            OPACITY_TRACK,
            BEAM_BUTTON_VISIBLE,
            OVERLAY_RESET_POSITION,
        ],
    },
    PreferencePage {
        id: DRAW_TAB,
        title: "Рисование",
        description: "Ctrl + левая кнопка мыши при управлении и просмотре",
        controls: &[
            DRAW_WIDTH_LABEL,
            DRAW_WIDTH,
            DRAW_LIFETIME_LABEL,
            DRAW_LIFETIME,
            DRAW_COLOR_LABEL,
            DRAW_COLOR,
            DRAW_OPACITY_LABEL,
            DRAW_OPACITY,
            DRAW_ERASER,
        ],
    },
    PreferencePage {
        id: NETWORK_TAB,
        title: "Сеть и интернет",
        description: "Адаптация потока и обнаружение компьютеров",
        controls: &[ADAPTIVE_NETWORK, AUTO_DISCOVERY, CONNECT_STOP],
    },
    PreferencePage {
        id: APP_TAB,
        title: "Приложение",
        description: "Оформление и обновления клиента",
        controls: &[
            THEME_STYLE_LABEL,
            THEME_STYLE,
            COLOR_MODE_LABEL,
            COLOR_MODE,
            UPDATE_AUTOCHECK,
            UPDATE_AUTOINSTALL,
            OPEN,
            UPDATES,
        ],
    },
];

fn show_preferences_page(window: HWND, id: i32) {
    unsafe {
        for page in &PREFERENCE_PAGES {
            let active = page.id == id;
            for &control in page.controls {
                ShowWindow(
                    GetDlgItem(window, control),
                    if active { SW_SHOWNA } else { SW_HIDE },
                );
            }
            if active {
                label(window, PREFERENCE_TITLE, page.title);
                label(window, PREFERENCE_DESCRIPTION, page.description);
                let index = PREFERENCE_PAGES
                    .iter()
                    .position(|candidate| candidate.id == id)
                    .unwrap_or_default();
                combo(window, PREFERENCE_SECTION, CB_SETCURSEL, index, 0);
            }
            InvalidateRect(GetDlgItem(window, page.id), ptr::null(), 0);
        }
        InvalidateRect(window, ptr::null(), 1);
    }
    settings_view::arrange(window, id);
}

fn preferences_page_active(window: HWND, id: i32) -> Option<bool> {
    let page = PREFERENCE_PAGES.iter().find(|page| page.id == id)?;
    Some(unsafe {
        GetWindowLongW(GetDlgItem(window, page.controls[0]), GWL_STYLE) as u32 & WS_VISIBLE != 0
    })
}

struct PreferencesDialog {
    settings: preferences::Settings,
    overlay: beam_media::viewer::OverlaySettings,
    reset_position: bool,
    accepted: bool,
}

fn preference_items() -> Vec<Item> {
    let mut items = vec![
        Item::button(PREFERENCE_BACK, [0, 0, 1, 1], "Назад"),
        Item::tag(PREFERENCE_PROFILE, [0, 1, 1, 1], "Профиль"),
        Item::dropdown(PREFERENCE_SECTION, [0, 2, 1, 15]),
    ];
    items.extend(
        PREFERENCE_PAGES.iter().enumerate().map(|(row, page)| {
            Item::button(page.id, [11, 43 + 20 * row as u16, 82, 17], page.title)
        }),
    );
    items.extend([
        Item::tag(PREFERENCE_TITLE, [114, 44, 223, 18], ""),
        Item::label(PREFERENCE_DESCRIPTION, [114, 65, 223, 13], ""),
        Item::button(MODE, [178, 8, 92, 15], "Рабочий"),
        Item::tag(
            PREFERENCE_VERSION,
            [274, 8, 63, 15],
            env!("CARGO_PKG_VERSION"),
        ),
        Item::label(DECODER_LABEL, [230, 88, 107, 12], "Декодирование видео"),
        Item::dropdown(DECODER, [230, 101, 107, 63]),
        Item::tag(RESOLUTION_LABEL, [114, 121, 106, 12], "Разрешение"),
        Item::dropdown(RESOLUTION, [114, 134, 106, 82]),
        Item::tag(FPS_LABEL, [230, 121, 107, 12], "Частота кадров"),
        Item::dropdown(FRAMERATE, [230, 134, 107, 82]),
        Item::label(BITRATE_LABEL, [114, 155, 106, 12], "Битрейт, Мбит/с"),
        Item::field(BITRATE, [117, 170, 100, 13], 0),
        Item::button(BITRATE_TRACK, [0, 3, 1, 1], "Битрейт видео"),
        Item::label(CODEC_LABEL, [230, 155, 107, 12], "Видеокодек"),
        Item::dropdown(CODEC, [230, 168, 107, 63]),
        preference_check(AUDIO, [114, 90, 106, 16], "Звук в сеансе"),
        Item::label(AUDIO_LAYOUT_LABEL, [230, 88, 107, 12], "Формат звука"),
        Item::dropdown(AUDIO_LAYOUT, [230, 101, 107, 63]),
        preference_check(VIEW_ONLY, [114, 88, 223, 17], "Только просмотр"),
        preference_check(PIP, [114, 88, 223, 17], "Показывать BeamPiP"),
        preference_check(FULLSCREEN, [114, 112, 223, 17], "Запускать во весь экран"),
        preference_check(STRETCH, [114, 133, 223, 17], "Растягивать изображение"),
        preference_check(
            BEAM_BUTTON_VISIBLE,
            [114, 88, 223, 17],
            "Показывать кнопку Beam",
        ),
        Item::label(
            OVERLAY_SCALE_LABEL,
            [114, 121, 106, 12],
            "Размер, % (75–125)",
        ),
        Item::field(OVERLAY_SCALE, [117, 136, 100, 13], ES_NUMBER),
        Item::button(SCALE_TRACK, [0, 4, 1, 1], "Размер кнопки"),
        Item::label(
            OVERLAY_OPACITY_LABEL,
            [230, 121, 107, 12],
            "Непрозрачность, % (45–100)",
        ),
        Item::field(OVERLAY_OPACITY, [233, 136, 101, 13], ES_NUMBER),
        Item::button(OPACITY_TRACK, [0, 5, 1, 1], "Непрозрачность кнопки"),
        Item::button(
            OVERLAY_RESET_POSITION,
            [114, 162, 125, 17],
            "Сбросить положение",
        ),
        Item::label(
            DRAW_WIDTH_LABEL,
            [114, 88, 106, 12],
            "Толщина кисти, пикс. (1–12)",
        ),
        Item::field(DRAW_WIDTH, [114, 102, 106, 15], ES_NUMBER),
        Item::label(
            DRAW_LIFETIME_LABEL,
            [230, 88, 107, 12],
            "Время до исчезновения, с (1–60)",
        ),
        Item::field(DRAW_LIFETIME, [230, 102, 107, 15], ES_NUMBER),
        Item::label(DRAW_COLOR_LABEL, [114, 122, 106, 12], "Цвет кисти"),
        Item::dropdown(DRAW_COLOR, [114, 134, 106, 64]),
        Item::label(DRAW_OPACITY_LABEL, [230, 122, 107, 12], "Непрозрачность, %"),
        Item::field(DRAW_OPACITY, [230, 134, 107, 15], ES_NUMBER),
        preference_check(DRAW_ERASER, [114, 162, 144, 16], "Использовать ластик"),
        preference_check(ADAPTIVE_NETWORK, [114, 88, 223, 17], "Адаптация к сети"),
        preference_check(
            AUTO_DISCOVERY,
            [114, 112, 223, 17],
            "Искать компьютеры при запуске",
        ),
        Item::button(CONNECT_STOP, [114, 139, 143, 17], "Отключить Beam Connect"),
        Item::label(THEME_STYLE_LABEL, [114, 88, 106, 12], "Стиль"),
        Item::dropdown(THEME_STYLE, [114, 101, 106, 63]),
        Item::label(COLOR_MODE_LABEL, [230, 88, 107, 12], "Цветовая схема"),
        Item::dropdown(COLOR_MODE, [230, 101, 107, 63]),
        preference_check(
            UPDATE_AUTOCHECK,
            [114, 126, 223, 17],
            "Проверять обновления автоматически",
        ),
        preference_check(
            UPDATE_AUTOINSTALL,
            [114, 150, 223, 17],
            "Скачивать и запускать общий установщик",
        ),
        Item::button(OPEN, [114, 170, 106, 16], "Открыть профиль…"),
        Item::button(UPDATES, [230, 170, 107, 16], "Проверить обновления"),
        Item::label(STATUS, [13, 196, 163, 14], ""),
        Item::button(IDCANCEL, [188, 194, 70, 20], "Отмена"),
        Item::button(IDOK, [265, 194, 72, 20], "Применить"),
    ]);
    items
}

fn get_preferences(owner: HWND, initial: preferences::Settings) -> Option<preferences::Settings> {
    let template = dialog_template(
        PREFERENCE_WIDTH,
        PREFERENCE_HEIGHT,
        "Beam",
        &preference_items(),
        false,
    );
    let mut dialog = PreferencesDialog {
        settings: initial,
        overlay: crate::session::load_overlay(),
        reset_position: false,
        accepted: false,
    };
    unsafe {
        DialogBoxIndirectParamW(
            GetModuleHandleW(ptr::null()),
            template.as_ptr().cast(),
            owner,
            Some(preferences_proc),
            (&mut dialog as *mut PreferencesDialog) as isize,
        );
    }
    dialog.accepted.then_some(dialog.settings)
}

const fn preference_check(id: i32, rect: [u16; 4], label: &'static str) -> Item {
    Item {
        id,
        rect,
        label,
        class: BUTTON,
        style: WS_TABSTOP | BS_AUTOCHECKBOX as u32,
    }
}

unsafe extern "system" fn preferences_proc(
    window: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> isize {
    if let Some(value) = theme::handle(window, message, wparam, lparam) {
        return value;
    }
    match message {
        WM_GETMINMAXINFO => return layout::handle(window, message, wparam, lparam, false),
        WM_SIZE if wparam != SIZE_MINIMIZED as usize => {
            settings_view::arrange(window, settings_view::active_page(window));
        }
        WM_DPICHANGED => {
            unsafe { PostMessageW(window, layout::REFLOW, 0, 0) };
            return 0;
        }
        layout::REFLOW => {
            theme::refit_rows(window, PREFERENCE_COMBOS);
            settings_view::arrange(window, settings_view::active_page(window));
        }
        WM_INITDIALOG => {
            unsafe { SetWindowLongPtrW(window, GWLP_USERDATA, lparam) };
            theme::init(window);
            let owner = unsafe { GetWindow(window, GW_OWNER) };
            settings_view::fit_owner(window, owner);
            show(window, STATUS, false);
            enable(
                window,
                CONNECT_STOP,
                unsafe { IsWindowEnabled(GetDlgItem(owner, CONNECT_STOP)) } != 0,
            );
            let dialog = unsafe { &*(lparam as *const PreferencesDialog) };
            preferences::initialize(window, dialog.settings);
            for page in &PREFERENCE_PAGES {
                add_combo(window, PREFERENCE_SECTION, page.title);
            }
            theme::install_preference_switches(window);
            settings_view::install_sliders(window);
            for (id, value) in [
                (OVERLAY_SCALE, dialog.overlay.scale),
                (OVERLAY_OPACITY, dialog.overlay.opacity),
                (DRAW_WIDTH, dialog.overlay.brush.width),
                (DRAW_LIFETIME, dialog.overlay.brush.lifetime),
                (DRAW_OPACITY, dialog.overlay.brush.opacity),
            ] {
                combo(window, id, EM_SETLIMITTEXT, 3, 0);
                label(window, id, &value.to_string());
            }
            let palette = beam_media::viewer::Brush::COLORS;
            for (_, name) in palette {
                add_combo(window, DRAW_COLOR, name);
            }
            let color = palette
                .iter()
                .position(|(color, _)| *color == dialog.overlay.brush.color)
                .unwrap_or_else(|| {
                    add_combo(window, DRAW_COLOR, "Пользовательский");
                    palette.len()
                });
            combo(window, DRAW_COLOR, CB_SETCURSEL, color, 0);
            combo(
                window,
                DRAW_ERASER,
                BM_SETCHECK,
                usize::from(dialog.overlay.brush.eraser),
                0,
            );
            combo(
                window,
                BEAM_BUTTON_VISIBLE,
                BM_SETCHECK,
                usize::from(dialog.overlay.classic_visible),
                0,
            );
            combo(
                window,
                STRETCH,
                BM_SETCHECK,
                usize::from(dialog.overlay.stretch),
                0,
            );
            theme::refit_rows(window, PREFERENCE_COMBOS);
            show_preferences_page(window, VIDEO_TAB);
        }
        WM_CLOSE => {
            unsafe { EndDialog(window, 0) };
        }
        WM_COMMAND => match (wparam & 0xffff) as i32 {
            field @ (BITRATE | OVERLAY_SCALE | OVERLAY_OPACITY)
                if (wparam >> 16) as u32 == EN_CHANGE as u32 =>
            {
                settings_view::redraw_slider(window, field);
            }
            PREFERENCE_SECTION if (wparam >> 16) as u32 == CBN_SELCHANGE => {
                let index = combo(window, PREFERENCE_SECTION, CB_GETCURSEL, 0, 0);
                if let Some(page) = PREFERENCE_PAGES.get(index as usize) {
                    status(window, "");
                    show_preferences_page(window, page.id);
                }
            }
            command @ (OPEN | UPDATES | CONNECT_STOP) => unsafe {
                PostMessageW(GetWindow(window, GW_OWNER), WM_COMMAND, command as usize, 0);
                EndDialog(window, 0);
            },
            page if PREFERENCE_PAGES.iter().any(|section| section.id == page) => {
                status(window, "");
                show_preferences_page(window, page);
            }
            OVERLAY_RESET_POSITION => {
                let data =
                    unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) } as *mut PreferencesDialog;
                if let Some(dialog) = unsafe { data.as_mut() } {
                    dialog.reset_position = true;
                    status(window, "Положение сбросится после применения.");
                }
            }
            UPDATE_AUTOCHECK => enable(
                window,
                UPDATE_AUTOINSTALL,
                combo(window, UPDATE_AUTOCHECK, BM_GETCHECK, 0, 0) == 1,
            ),
            MODE => {
                let data =
                    unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) } as *mut PreferencesDialog;
                let Some(dialog) = (unsafe { data.as_mut() }) else {
                    return 0;
                };
                if let Some(settings) = preferences::switch_in_dialog(window, dialog.settings) {
                    dialog.settings = settings;
                    theme::refit_rows(window, PREFERENCE_COMBOS);
                    status(window, "");
                } else {
                    show_preferences_page(window, VIDEO_TAB);
                    status(window, "Укажите битрейт от 1 до 50 Мбит/с.");
                    unsafe { SetFocus(GetDlgItem(window, BITRATE)) };
                }
            }
            IDCANCEL => {
                unsafe { EndDialog(window, 0) };
            }
            IDOK | PREFERENCE_BACK => {
                let data =
                    unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) } as *mut PreferencesDialog;
                let Some(dialog) = (unsafe { data.as_mut() }) else {
                    return 0;
                };
                let Some(settings) = preferences::from_window(window, dialog.settings) else {
                    show_preferences_page(window, VIDEO_TAB);
                    status(window, "Укажите битрейт от 1 до 50 Мбит/с.");
                    unsafe { SetFocus(GetDlgItem(window, BITRATE)) };
                    return 1;
                };
                let mut overlay = dialog.overlay;
                for (page, id, range, setting, error) in [
                    (
                        OVERLAY_TAB,
                        OVERLAY_SCALE,
                        75..=125,
                        &mut overlay.scale,
                        "Укажите размер от 75 до 125%.",
                    ),
                    (
                        OVERLAY_TAB,
                        OVERLAY_OPACITY,
                        45..=100,
                        &mut overlay.opacity,
                        "Укажите непрозрачность кнопки от 45 до 100%.",
                    ),
                    (
                        DRAW_TAB,
                        DRAW_WIDTH,
                        1..=12,
                        &mut overlay.brush.width,
                        "Укажите толщину кисти от 1 до 12 пикселей.",
                    ),
                    (
                        DRAW_TAB,
                        DRAW_LIFETIME,
                        1..=60,
                        &mut overlay.brush.lifetime,
                        "Укажите время исчезновения от 1 до 60 секунд.",
                    ),
                    (
                        DRAW_TAB,
                        DRAW_OPACITY,
                        20..=100,
                        &mut overlay.brush.opacity,
                        "Укажите непрозрачность кисти от 20 до 100%.",
                    ),
                ] {
                    let Some(value) = field_text(window, id, 3)
                        .trim()
                        .parse::<u8>()
                        .ok()
                        .filter(|value| range.contains(value))
                    else {
                        show_preferences_page(window, page);
                        status(window, error);
                        unsafe { SetFocus(GetDlgItem(window, id)) };
                        return 1;
                    };
                    *setting = value;
                }
                overlay.classic_visible =
                    combo(window, BEAM_BUTTON_VISIBLE, BM_GETCHECK, 0, 0) == 1;
                overlay.stretch = combo(window, STRETCH, BM_GETCHECK, 0, 0) == 1;
                overlay.brush.eraser = combo(window, DRAW_ERASER, BM_GETCHECK, 0, 0) == 1;
                let color = combo(window, DRAW_COLOR, CB_GETCURSEL, 0, 0) as usize;
                if let Some((color, _)) = beam_media::viewer::Brush::COLORS.get(color) {
                    overlay.brush.color = *color;
                }
                if overlay.classic_visible != dialog.overlay.classic_visible
                    || overlay.scale != dialog.overlay.scale
                    || overlay.opacity != dialog.overlay.opacity
                    || overlay.stretch != dialog.overlay.stretch
                    || overlay.brush != dialog.overlay.brush
                    || dialog.reset_position
                {
                    // Retain preferences changed by a running viewer.
                    let mut saved = crate::session::load_overlay();
                    if overlay.classic_visible != dialog.overlay.classic_visible {
                        saved.classic_visible = overlay.classic_visible;
                    }
                    if overlay.brush.width != dialog.overlay.brush.width {
                        saved.brush.width = overlay.brush.width;
                    }
                    if overlay.brush.lifetime != dialog.overlay.brush.lifetime {
                        saved.brush.lifetime = overlay.brush.lifetime;
                    }
                    if overlay.brush.opacity != dialog.overlay.brush.opacity {
                        saved.brush.opacity = overlay.brush.opacity;
                    }
                    if overlay.brush.color != dialog.overlay.brush.color {
                        saved.brush.color = overlay.brush.color;
                    }
                    if overlay.brush.eraser != dialog.overlay.brush.eraser {
                        saved.brush.eraser = overlay.brush.eraser;
                    }
                    if overlay.stretch != dialog.overlay.stretch {
                        saved.stretch = overlay.stretch;
                    }
                    if overlay.scale != dialog.overlay.scale {
                        saved.scale = overlay.scale;
                    }
                    if overlay.opacity != dialog.overlay.opacity {
                        saved.opacity = overlay.opacity;
                    }
                    if dialog.reset_position {
                        saved.x = 0.0;
                        saved.y = 0.0;
                    }
                    if let Err(error) = crate::session::save_overlay(saved) {
                        status(window, &format!("Не удалось сохранить оверлей. {error}"));
                        return 1;
                    }
                }
                dialog.settings = settings;
                dialog.accepted = true;
                unsafe { EndDialog(window, 0) };
            }
            _ => return 0,
        },
        _ => return 0,
    }
    1
}

struct CredentialsDialog<'a> {
    found: Option<(&'a str, &'a str)>,
    result: Option<SignIn>,
}

fn get_credentials(owner: HWND, found: Option<(&str, &str)>) -> Option<SignIn> {
    let items = [
        Item::heading([14, 7, 271, 26], "Добавить компьютер"),
        Item::label(
            -1,
            [16, 42, 268, 12],
            "IP-адрес, имя, Beam ID или ссылка-приглашение",
        ),
        Item::field(ADDRESS, [19, 58, 262, 13], 0),
        Item::label(-1, [16, 78, 268, 12], "Имя пользователя Beam"),
        Item::field(USER, [19, 94, 262, 13], 0),
        Item::label(-1, [16, 114, 268, 12], "Пароль"),
        Item::field(PASSWORD, [19, 130, 262, 13], ES_PASSWORD),
        Item::label(STATUS, [16, 153, 268, 17], ""),
        Item::button(IDOK, [124, 175, 83, 22], "Войти"),
        Item::button(IDCANCEL, [213, 175, 71, 22], "Отмена"),
    ];
    let template = dialog_template(300, 209, "Beam — добавление компьютера", &items, false);
    let mut dialog = CredentialsDialog {
        found,
        result: None,
    };
    unsafe {
        DialogBoxIndirectParamW(
            GetModuleHandleW(ptr::null()),
            template.as_ptr().cast(),
            owner,
            Some(credentials_proc),
            &mut dialog as *mut CredentialsDialog<'_> as isize,
        );
    }
    dialog.result
}

unsafe extern "system" fn credentials_proc(
    window: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> isize {
    if let Some(value) = theme::handle(window, message, wparam, lparam) {
        return value;
    }
    match message {
        WM_INITDIALOG => {
            unsafe { SetWindowLongPtrW(window, GWLP_USERDATA, lparam) };
            theme::init(window);
            for (id, limit) in [
                (ADDRESS, invitation::MAX_LENGTH + 1),
                (USER, 64),
                (PASSWORD, 4096),
            ] {
                combo(window, id, EM_SETLIMITTEXT, limit, 0);
            }
            let dialog = unsafe { &*(lparam as *const CredentialsDialog<'_>) };
            if let Some((address, _)) = dialog.found {
                label(window, ADDRESS, address);
                combo(window, ADDRESS, EM_SETREADONLY, 1, 0);
                unsafe { SetFocus(GetDlgItem(window, USER)) };
                return 0;
            }
        }
        WM_COMMAND => match (wparam & 0xffff) as i32 {
            IDOK => {
                let data = unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) }
                    as *mut CredentialsDialog<'_>;
                let Some(dialog) = (unsafe { data.as_mut() }) else {
                    return 0;
                };
                let address = field_text(window, ADDRESS, invitation::MAX_LENGTH + 1);
                let user = field_text(window, USER, 64);
                let password = field_text(window, PASSWORD, 4096);
                let (address, user) = (address.trim(), user.trim());
                if address.is_empty() || user.is_empty() || password.is_empty() {
                    status(window, "Заполните адрес, имя пользователя и пароль.");
                    return 1;
                }
                let target = if address.starts_with(invitation::SCHEME) {
                    match Invitation::parse(address) {
                        Ok(invitation) => Some(Target::Invitation(invitation)),
                        Err(error) => {
                            status(window, &error.to_string());
                            unsafe { SetFocus(GetDlgItem(window, ADDRESS)) };
                            return 1;
                        }
                    }
                } else if address.len() <= 512 {
                    BeamId::parse(address).map(Target::Id)
                } else {
                    status(window, "Слишком длинный адрес компьютера.");
                    return 1;
                };
                dialog.result = Some(SignIn {
                    credentials: Credentials {
                        address: target
                            .is_none()
                            .then(|| address.to_owned())
                            .unwrap_or_default(),
                        expected_host: dialog.found.map(|(_, id)| id.to_owned()),
                        user: user.to_owned(),
                        password,
                    },
                    target,
                });
                close_credentials(window);
            }
            IDCANCEL => close_credentials(window),
            _ => return 0,
        },
        WM_CLOSE => close_credentials(window),
        _ => return 0,
    }
    1
}

fn field_text(window: HWND, id: i32, max: usize) -> Zeroizing<String> {
    let mut buffer = Zeroizing::new(vec![0_u16; max + 1]);
    let length = unsafe { GetDlgItemTextW(window, id, buffer.as_mut_ptr(), buffer.len() as i32) };
    Zeroizing::new(String::from_utf16(&buffer[..length as usize]).unwrap_or_default())
}

fn close_credentials(window: HWND) {
    unsafe {
        SetDlgItemTextW(window, ADDRESS, [0_u16].as_ptr());
        SetDlgItemTextW(window, PASSWORD, [0_u16].as_ptr());
        EndDialog(window, 0);
    }
}

fn dialog_template(width: u16, height: u16, title: &str, items: &[Item], main: bool) -> Vec<u32> {
    let mut words = Vec::<u16>::new();
    let dword =
        |words: &mut Vec<u16>, value: u32| words.extend([value as u16, (value >> 16) as u16]);
    dword(
        &mut words,
        WS_POPUP
            | WS_CAPTION
            | WS_SYSMENU
            | if main || items.iter().any(|item| item.id == PREFERENCE_BACK) {
                WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX
            } else {
                DS_MODALFRAME as u32
            }
            | DS_CENTER as u32
            | DS_SETFONT as u32,
    );
    dword(&mut words, 0);
    words.extend([
        items.len() as u16 + u16::from(main),
        0,
        0,
        width,
        height,
        0,
        0,
    ]);
    words.extend(wide(title));
    words.push(10);
    words.extend(wide(theme::Font::family()));
    for item in items.iter().chain(main.then_some(&IMPORT)) {
        if words.len() % 2 != 0 {
            words.push(0);
        }
        let visibility = if main
            && matches!(
                item.id,
                HOST_RIGHT
                    | GRID_TOGGLE
                    | LIST_TOGGLE
                    | FOOTER
                    | DISPLAY_AREA
                    | DISPLAY_BACK
                    | DISPLAY_TITLE
                    | LOADING_VIEW
                    | IDOK
                    | OPEN
                    | UPDATES
                    | CONNECT_STOP
                    | STATUS
            ) {
            0
        } else {
            WS_VISIBLE
        };
        dword(&mut words, item.style | WS_CHILD | visibility);
        dword(&mut words, 0);
        words.extend(item.rect);
        words.extend([item.id as u16, 0xffff, item.class]);
        words.extend(wide(item.label));
        words.push(0);
    }
    // Win32 requires DWORD alignment for the whole template and each item.
    words
        .chunks(2)
        .map(|pair| u32::from(pair[0]) | (u32::from(pair.get(1).copied().unwrap_or(0)) << 16))
        .collect()
}
