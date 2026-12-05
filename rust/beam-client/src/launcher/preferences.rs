use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    path::Path,
    process::Command,
    ptr,
    time::{SystemTime, UNIX_EPOCH},
};

use beam_client_core::profiles::{Mode, StreamOptions};
use beam_media::{AudioLayout, VideoCodec, VideoMode};
use beam_protocol::Result;
use serde::{Deserialize, Deserializer, Serialize, Serializer};
use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::MapWindowPoints,
    System::LibraryLoader::GetModuleHandleW,
    UI::{Controls::EM_SETLIMITTEXT, Input::KeyboardAndMouse::SetFocus, WindowsAndMessaging::*},
};

use super::{
    ADAPTIVE_NETWORK, AUDIO, AUDIO_LAYOUT, AUTO_DISCOVERY, BITRATE, CODEC, COLOR_MODE, DECODER,
    FRAMERATE, FULLSCREEN, Item, MODE, PIP, QUALITY, QUALITY_BITRATE, QUALITY_MORE, RESOLUTION,
    THEME_STYLE, UPDATE_AUTOCHECK, UPDATE_AUTOINSTALL, VIEW_ONLY, add_combo, client_directory,
    combo, dialog_template, enable, field_text, label, layout,
    theme::{self, Appearance, ColorMode, Style},
};
use crate::{
    profiles,
    video_probe::{StreamProfile, supported_mode},
};

const RESOLUTIONS: [(i32, i32); 4] = [(640, 360), (960, 540), (1280, 720), (1920, 1080)];
const FRAMERATES: [i32; 5] = [24, 30, 60, 90, 120];

fn legacy_stream_profile() -> StreamProfile {
    StreamProfile::Manual
}
const STYLES: [(Style, &str); 2] = [(Style::Beam, "Beam"), (Style::Swiss, "Неошвейцарская")];
const COLOR_MODES: [(ColorMode, &str); 3] = [
    (ColorMode::System, "Как в системе"),
    (ColorMode::Light, "Светлая"),
    (ColorMode::Dark, "Тёмная"),
];

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(default)]
pub(super) struct StreamSettings {
    pub(super) width: i32,
    pub(super) height: i32,
    pub(super) fps: i32,
    #[serde(
        rename = "bitrate_mbps",
        deserialize_with = "read_mbps",
        serialize_with = "write_mbps"
    )]
    pub(super) bitrate_kbps: i32,
    #[serde(default = "legacy_stream_profile")]
    pub(super) stream_profile: StreamProfile,
    pub(super) audio_channels: i32,
    pub(super) prefer_hevc: bool,
    pub(super) prefer_av1: bool,
}

impl Default for StreamSettings {
    fn default() -> Self {
        let options = StreamOptions::default();
        Self {
            width: options.width,
            height: options.height,
            fps: options.fps,
            bitrate_kbps: options.bitrate_kbps,
            stream_profile: StreamProfile::Auto,
            audio_channels: AudioLayout::Stereo.channels(),
            prefer_hevc: false,
            prefer_av1: false,
        }
    }
}

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
struct ProfileOptions {
    audio: bool,
    #[serde(default)]
    clipboard: bool,
    software_decoding: bool,
    adaptive_network: bool,
    view_only: bool,
    fullscreen: bool,
    pip: bool,
    auto_discovery: bool,
    appearance: Appearance,
}

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(default)]
pub struct Settings {
    // Keep the active profile in the flat format used by earlier Rust builds.
    #[serde(flatten)]
    pub(super) stream: StreamSettings,
    #[serde(skip_serializing_if = "Option::is_none")]
    other_mode: Option<StreamSettings>,
    #[serde(skip_serializing_if = "Option::is_none")]
    other_options: Option<ProfileOptions>,
    pub(super) audio: bool,
    pub(super) clipboard: bool,
    pub(super) software_decoding: bool,
    pub(super) adaptive_network: bool,
    pub view_only: bool,
    pub fullscreen: bool,
    full_capture: bool,
    pub pip: bool,
    pub update_autocheck: bool,
    pub update_autoinstall: bool,
    pub auto_discovery: bool,
    pub grid_cards: bool,
    pub show_offline: bool,
    pub appearance: Appearance,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            stream: StreamSettings::default(),
            other_mode: None,
            other_options: None,
            audio: false,
            clipboard: false,
            software_decoding: false,
            adaptive_network: true,
            view_only: true,
            fullscreen: false,
            full_capture: false,
            pip: false,
            update_autocheck: true,
            update_autoinstall: false,
            auto_discovery: true,
            grid_cards: true,
            show_offline: false,
            appearance: Appearance::default(),
        }
    }
}

impl StreamSettings {
    fn audio_layout(self) -> AudioLayout {
        AudioLayout::from_channels(self.audio_channels).unwrap_or_default()
    }

    fn summary(self) -> String {
        format!("{} × {} · {} FPS", self.width, self.height, self.fps)
    }

    fn codec(self) -> VideoCodec {
        if self.prefer_av1 {
            VideoCodec::Av1
        } else if self.prefer_hevc {
            VideoCodec::Hevc
        } else {
            VideoCodec::H264
        }
    }

    fn mode(self) -> VideoMode {
        VideoMode {
            width: self.width,
            height: self.height,
            fps: self.fps,
            bitrate_kbps: self.bitrate_kbps,
        }
    }

    pub(super) fn is_supported(self) -> bool {
        supported_mode(&self.mode())
    }
}

impl Settings {
    pub fn audio(self) -> bool {
        self.audio
    }

    pub fn toggle_audio(mut self) -> Self {
        self.audio = !self.audio;
        self
    }

    pub fn summary(self) -> String {
        self.stream.summary()
    }

    pub fn mode_name(self) -> &'static str {
        if self.full_capture {
            "Полный захват"
        } else {
            "Рабочий"
        }
    }

    pub(super) fn full_capture(self) -> bool {
        self.full_capture
    }

    pub(super) fn manual_bitrate(self) -> bool {
        self.stream.stream_profile == StreamProfile::Manual
    }

    pub(super) fn initialize_profiles(&mut self) {
        if self.other_options.is_none() {
            self.switch_mode();
            self.switch_mode();
        }
    }

    pub(super) fn requested_mode(self) -> super::scenes::RequestedMode {
        super::scenes::RequestedMode {
            width: self.stream.width,
            height: self.stream.height,
            fps: self.stream.fps,
        }
    }

    pub fn switch_mode(&mut self) {
        let current = ProfileOptions {
            audio: self.audio,
            clipboard: self.clipboard,
            software_decoding: self.software_decoding,
            adaptive_network: self.adaptive_network,
            view_only: self.view_only,
            fullscreen: self.fullscreen,
            pip: self.pip,
            auto_discovery: self.auto_discovery,
            appearance: self.appearance,
        };
        if let Some(other) = self.other_options.replace(current) {
            self.audio = other.audio;
            self.clipboard = other.clipboard;
            self.software_decoding = other.software_decoding;
            self.adaptive_network = other.adaptive_network;
            self.view_only = other.view_only;
            self.fullscreen = other.fullscreen;
            self.pip = other.pip;
            self.auto_discovery = other.auto_discovery;
            self.appearance = other.appearance;
        }
        let next = self.other_mode.replace(self.stream).unwrap_or(self.stream);
        self.stream = next;
        self.full_capture = Mode::from_full_capture(self.full_capture).other() == Mode::FullCapture;
    }

    pub fn append_args(self, command: &mut Command) {
        let mode = self.stream.mode();
        command
            .arg("--size")
            .arg(format!("{}x{}", mode.width, mode.height))
            .arg("--fps")
            .arg(mode.fps.to_string())
            .arg("--bitrate")
            .arg(mode.bitrate_kbps.to_string());
        command.arg(if self.audio {
            "--audio"
        } else {
            "--start-muted"
        });
        let audio = self.stream.audio_layout();
        if self.audio && audio != AudioLayout::Stereo {
            command.args(["--audio-layout", audio.argument()]);
        }
        if !self.view_only {
            command.arg("--control");
        }
        if self.clipboard {
            command.arg("--clipboard");
        }
        if self.fullscreen {
            command.arg("--fullscreen");
        }
        if self.full_capture {
            command.arg("--full-capture");
        }
        if self.pip {
            command.arg("--pip");
        }
        if self.software_decoding {
            command.arg("--software-decoding");
        }
        if !self.adaptive_network {
            command.arg("--fixed-bitrate");
        }
        let codec = self.stream.codec();
        if codec != VideoCodec::H264 {
            command.args(["--codec", codec.argument()]);
        }
    }
}

fn read_mbps<'de, D: Deserializer<'de>>(deserializer: D) -> std::result::Result<i32, D::Error> {
    f64::deserialize(deserializer).map(|value| (value * 1_000.0).round() as i32)
}

fn write_mbps<S: Serializer>(value: &i32, serializer: S) -> std::result::Result<S::Ok, S::Error> {
    if value % 1_000 == 0 {
        serializer.serialize_i32(value / 1_000)
    } else {
        serializer.serialize_f64(f64::from(*value) / 1_000.0)
    }
}

pub(super) fn display_mbps(kbps: i32) -> String {
    format!("{}.{:03}", kbps / 1_000, kbps % 1_000)
        .trim_end_matches('0')
        .trim_end_matches('.')
        .to_owned()
}

pub enum QualityChoice {
    Changed(Settings),
    Advanced(Settings),
}

fn choices<T: Copy + PartialEq>(presets: &[T], current: T) -> impl Iterator<Item = T> + '_ {
    presets
        .iter()
        .copied()
        .chain((!presets.contains(&current)).then_some(current))
}

struct QuickQuality {
    owner: HWND,
    settings: Settings,
    resolutions: Vec<(i32, i32)>,
    rates: Vec<i32>,
    advanced: bool,
}

impl QuickQuality {
    fn open(owner: HWND, settings: Settings) -> Option<QualityChoice> {
        let stream = settings.stream;
        let mut dialog = Self {
            owner,
            settings,
            resolutions: choices(&RESOLUTIONS, (stream.width, stream.height)).collect(),
            rates: choices(&FRAMERATES, stream.fps).collect(),
            advanced: false,
        };
        dialog.rates.sort_unstable();
        let items = [
            Item::tag(super::RESOLUTION_LABEL, [8, 8, 135, 14], "Разрешение"),
            Item::dropdown(RESOLUTION, [8, 24, 135, 91]),
            Item::tag(super::FPS_LABEL, [8, 45, 135, 14], "Частота кадров"),
            Item::dropdown(FRAMERATE, [8, 61, 135, 91]),
            Item::tag(QUALITY_BITRATE, [8, 82, 135, 15], ""),
            Item::button(QUALITY_MORE, [8, 102, 135, 16], "Все параметры →"),
        ];
        let mut template = dialog_template(151, 125, "Beam", &items, false);
        template[0] = WS_POPUP | DS_SETFONT as u32;
        template[1] = WS_EX_TOOLWINDOW;
        let window = unsafe {
            CreateDialogIndirectParamW(
                GetModuleHandleW(ptr::null()),
                template.as_ptr().cast(),
                owner,
                Some(quick_proc),
                &mut dialog as *mut Self as isize,
            )
        };
        if window.is_null() {
            return None;
        }
        unsafe {
            ShowWindow(window, SW_SHOW);
            SetFocus(GetDlgItem(window, RESOLUTION));
            let mut message = MSG::default();
            while IsWindow(window) != 0 {
                let ready = GetMessageW(&mut message, ptr::null_mut(), 0, 0);
                if ready <= 0 {
                    DestroyWindow(window);
                    if ready == 0 {
                        PostQuitMessage(message.wParam as i32);
                    }
                    break;
                }
                if IsDialogMessageW(window, &message) == 0 {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        if dialog.advanced {
            Some(QualityChoice::Advanced(dialog.settings))
        } else if settings != dialog.settings {
            Some(QualityChoice::Changed(dialog.settings))
        } else {
            None
        }
    }

    fn set_bitrate_label(&self, window: HWND) {
        let stream = self.settings.stream;
        let text = format!("Битрейт: {} Мбит/с", display_mbps(stream.bitrate_kbps));
        label(window, QUALITY_BITRATE, &text);
    }

    fn position(&self, window: HWND) {
        let mut anchor = RECT::default();
        let mut owner = RECT::default();
        unsafe {
            GetClientRect(self.owner, &mut owner);
            MapWindowPoints(
                self.owner,
                ptr::null_mut(),
                (&mut owner as *mut RECT).cast(),
                2,
            );
            GetWindowRect(GetDlgItem(self.owner, QUALITY), &mut anchor);
        }
        let dpi = layout::dpi(self.owner);
        let px = |value| layout::scale(value, dpi);
        let width = px(304).min(owner.right - owner.left - px(16)).max(1);
        let height = px(240);
        let x = (anchor.right - width).clamp(
            owner.left + px(8),
            (owner.right - width - px(8)).max(owner.left + px(8)),
        );
        let y = if anchor.bottom + height + px(14) <= owner.bottom {
            anchor.bottom + px(6)
        } else {
            (anchor.top - height - px(6)).max(owner.top + px(8))
        };
        unsafe {
            SetWindowPos(
                window,
                ptr::null_mut(),
                x,
                y,
                width,
                height,
                SWP_NOZORDER | SWP_NOACTIVATE,
            );
            for (id, top, size) in [
                (super::RESOLUTION_LABEL, 15, 19),
                (RESOLUTION, 41, 210),
                (super::FPS_LABEL, 90, 19),
                (FRAMERATE, 116, 210),
                (QUALITY_BITRATE, 167, 20),
                (QUALITY_MORE, 197, 28),
            ] {
                MoveWindow(
                    GetDlgItem(window, id),
                    px(16),
                    px(top),
                    width - px(32),
                    px(size),
                    0,
                );
            }
        }
    }
}

unsafe extern "system" fn quick_proc(
    window: HWND,
    message: u32,
    wparam: usize,
    lparam: isize,
) -> isize {
    if message == WM_INITDIALOG {
        unsafe { SetWindowLongPtrW(window, GWLP_USERDATA, lparam) };
    }
    if let Some(result) = theme::handle(window, message, wparam, lparam) {
        return result;
    }
    let pointer = unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) } as *mut QuickQuality;
    if pointer.is_null() {
        return 0;
    }
    match message {
        WM_INITDIALOG => {
            let dialog = unsafe { &*pointer };
            let stream = dialog.settings.stream;
            for (index, &(w, h)) in dialog.resolutions.iter().enumerate() {
                add_combo(window, RESOLUTION, &format!("{w} × {h}"));
                if (w, h) == (stream.width, stream.height) {
                    combo(window, RESOLUTION, CB_SETCURSEL, index, 0);
                }
            }
            for (index, &fps) in dialog.rates.iter().enumerate() {
                add_combo(window, FRAMERATE, &format!("{fps} FPS"));
                if fps == stream.fps {
                    combo(window, FRAMERATE, CB_SETCURSEL, index, 0);
                }
            }
            dialog.set_bitrate_label(window);
            dialog.position(window);
            theme::refit_rows(window, &[RESOLUTION, FRAMERATE]);
            return 0;
        }
        WM_ACTIVATE if wparam as u16 as u32 == WA_INACTIVE => unsafe {
            PostMessageW(window, WM_CLOSE, 0, 0);
        },
        WM_CLOSE => unsafe {
            DestroyWindow(window);
        },
        WM_COMMAND => match wparam as u16 as i32 {
            IDCANCEL => unsafe {
                DestroyWindow(window);
            },
            QUALITY_MORE => unsafe {
                (*pointer).advanced = true;
                DestroyWindow(window);
            },
            id @ (RESOLUTION | FRAMERATE) if (wparam >> 16) as u32 == CBN_SELCHANGE => {
                let dialog = unsafe { &mut *pointer };
                let index = combo(window, id, CB_GETCURSEL, 0, 0) as usize;
                let mut stream = dialog.settings.stream;
                if id == RESOLUTION
                    && let Some(&size) = dialog.resolutions.get(index)
                {
                    (stream.width, stream.height) = size;
                }
                if id == FRAMERATE
                    && let Some(&fps) = dialog.rates.get(index)
                {
                    stream.fps = fps;
                }
                if stream != dialog.settings.stream && stream.is_supported() {
                    stream.stream_profile = StreamProfile::Manual;
                    dialog.settings.stream = stream;
                    dialog.set_bitrate_label(window);
                }
            }
            _ => {}
        },
        _ => return 0,
    }
    1
}

pub fn quick_quality(window: HWND, settings: Settings) -> Option<QualityChoice> {
    QuickQuality::open(window, settings)
}

pub fn initialize(window: HWND, settings: Settings) {
    label(window, MODE, settings.mode_name());
    show_stream(window, settings.stream);
    load_choices(window, THEME_STYLE, &STYLES, settings.appearance.style);
    load_choices(
        window,
        COLOR_MODE,
        &COLOR_MODES,
        settings.appearance.color_mode,
    );
    for (id, selected) in [
        (VIEW_ONLY, settings.view_only),
        (PIP, settings.pip),
        (FULLSCREEN, settings.fullscreen),
        (AUDIO, settings.audio),
        (AUTO_DISCOVERY, settings.auto_discovery),
        (ADAPTIVE_NETWORK, settings.adaptive_network),
        (UPDATE_AUTOCHECK, settings.update_autocheck),
        (UPDATE_AUTOINSTALL, settings.update_autoinstall),
    ] {
        combo(window, id, BM_SETCHECK, usize::from(selected), 0);
    }
    enable(window, UPDATE_AUTOINSTALL, settings.update_autocheck);
    load_choices(
        window,
        DECODER,
        &[
            (false, "Авто (GPU при поддержке)"),
            (true, "Программное (CPU)"),
        ],
        settings.software_decoding,
    );
}

fn show_stream(window: HWND, stream: StreamSettings) {
    let resolution = (stream.width, stream.height);
    combo(window, RESOLUTION, CB_RESETCONTENT, 0, 0);
    for (index, (width, height)) in choices(&RESOLUTIONS, resolution).enumerate() {
        add_combo(window, RESOLUTION, &format!("{width} × {height}"));
        if (width, height) == resolution {
            combo(window, RESOLUTION, CB_SETCURSEL, index, 0);
        }
    }
    combo(window, FRAMERATE, CB_RESETCONTENT, 0, 0);
    for (index, fps) in choices(&FRAMERATES, stream.fps).enumerate() {
        add_combo(window, FRAMERATE, &format!("{fps} FPS"));
        if fps == stream.fps {
            combo(window, FRAMERATE, CB_SETCURSEL, index, 0);
        }
    }
    load_choices(
        window,
        AUDIO_LAYOUT,
        &[
            (AudioLayout::Stereo, "Стерео (2.0)"),
            (AudioLayout::Surround51, "Объёмный 5.1"),
            (AudioLayout::Surround71, "Объёмный 7.1"),
        ],
        stream.audio_layout(),
    );
    load_choices(
        window,
        CODEC,
        &[
            (VideoCodec::H264, "H.264"),
            (VideoCodec::Hevc, "Предпочитать HEVC"),
            (VideoCodec::Av1, "Предпочитать AV1"),
        ],
        stream.codec(),
    );
    combo(window, BITRATE, EM_SETLIMITTEXT, 6, 0);
    label(window, BITRATE, &display_mbps(stream.bitrate_kbps));
}

fn load_choices<T: Copy + Eq>(window: HWND, id: i32, choices: &[(T, &str)], current: T) {
    combo(window, id, CB_RESETCONTENT, 0, 0);
    for (row, &(choice, name)) in choices.iter().enumerate() {
        add_combo(window, id, name);
        if choice == current {
            combo(window, id, CB_SETCURSEL, row, 0);
        }
    }
}

fn read_stream(window: HWND, initial: StreamSettings) -> Option<StreamSettings> {
    let (width, height) = choices(&RESOLUTIONS, (initial.width, initial.height)).nth(combo(
        window,
        RESOLUTION,
        CB_GETCURSEL,
        0,
        0,
    )
        as usize)?;
    let fps = choices(&FRAMERATES, initial.fps)
        .nth(combo(window, FRAMERATE, CB_GETCURSEL, 0, 0) as usize)?;
    let mbps = field_text(window, BITRATE, 6)
        .replace(',', ".")
        .parse::<f64>()
        .ok()?;
    let bitrate_kbps = (mbps * 1_000.0).round() as i32;
    let audio_channels = AudioLayout::ALL
        .get(combo(window, AUDIO_LAYOUT, CB_GETCURSEL, 0, 0) as usize)?
        .channels();
    let codec = combo(window, CODEC, CB_GETCURSEL, 0, 0);
    let stream = StreamSettings {
        width,
        height,
        fps,
        bitrate_kbps,
        stream_profile: StreamProfile::Manual,
        audio_channels,
        prefer_hevc: codec == 1,
        prefer_av1: codec == 2,
    };
    stream.is_supported().then_some(stream)
}

pub(super) fn switch_in_dialog(window: HWND, settings: Settings) -> Option<Settings> {
    let mut settings = from_window(window, settings)?;
    settings.switch_mode();
    initialize(window, settings);
    Some(settings)
}

pub fn from_window(window: HWND, initial: Settings) -> Option<Settings> {
    let stream = read_stream(window, initial.stream)?;
    let audio = combo(window, AUDIO, BM_GETCHECK, 0, 0) == 1;
    let adaptive_network = combo(window, ADAPTIVE_NETWORK, BM_GETCHECK, 0, 0) == 1;
    let software_decoding = combo(window, DECODER, CB_GETCURSEL, 0, 0) == 1;
    let update_autocheck = combo(window, UPDATE_AUTOCHECK, BM_GETCHECK, 0, 0) == 1;
    let update_autoinstall = combo(window, UPDATE_AUTOINSTALL, BM_GETCHECK, 0, 0) == 1;
    let auto_discovery = combo(window, AUTO_DISCOVERY, BM_GETCHECK, 0, 0) == 1;
    let appearance = Appearance {
        style: STYLES
            .get(combo(window, THEME_STYLE, CB_GETCURSEL, 0, 0) as usize)
            .map_or(initial.appearance.style, |(style, _)| *style),
        color_mode: COLOR_MODES
            .get(combo(window, COLOR_MODE, CB_GETCURSEL, 0, 0) as usize)
            .map_or(initial.appearance.color_mode, |(mode, _)| *mode),
    };
    Some(Settings {
        stream,
        audio,
        adaptive_network,
        software_decoding,
        update_autocheck,
        update_autoinstall,
        auto_discovery,
        view_only: combo(window, VIEW_ONLY, BM_GETCHECK, 0, 0) == 1,
        pip: combo(window, PIP, BM_GETCHECK, 0, 0) == 1,
        fullscreen: combo(window, FULLSCREEN, BM_GETCHECK, 0, 0) == 1,
        appearance,
        ..initial
    })
}

pub fn load() -> Result<Settings> {
    let result = load_from(&client_directory()?);
    if result.as_ref().is_err_and(|error| {
        error
            .downcast_ref::<io::Error>()
            .is_some_and(|error| error.kind() == io::ErrorKind::NotFound)
    }) {
        return profiles::with_settings(profiles::portable_ini().as_deref(), |legacy| {
            Ok(from_legacy(legacy))
        });
    }
    result
}

fn from_legacy(legacy: &dyn profiles::Settings) -> Settings {
    let read = |key: &str| legacy.value(key).ok().flatten();
    let number = |key: &str| read(key).and_then(|value| value.parse::<i32>().ok());
    let boolean = |key: &str| {
        read(key).and_then(|value| match value.as_str() {
            "true" | "1" => Some(true),
            "false" | "0" => Some(false),
            _ => None,
        })
    };

    let full = number("beammode") == Some(0);
    let mut settings = Settings {
        full_capture: full,
        stream: legacy_stream(legacy, full),
        other_mode: Some(legacy_stream(legacy, !full)),
        ..Settings::default()
    };
    // Keep an explicit previous choice and retain the new client's view-only
    // default when the legacy installation never saved that preference.
    settings.view_only = boolean("beamviewonly").unwrap_or(settings.view_only);
    settings.audio = boolean("beamstartaudio").unwrap_or(settings.audio);
    settings.pip = boolean("beampip").unwrap_or(settings.pip);
    let group = if full { "modefull" } else { "modework" };
    settings.clipboard = boolean(&format!(r"{group}\beamclipboard"))
        .or_else(|| boolean("beamclipboard"))
        .unwrap_or(false);
    settings.fullscreen = matches!(
        number(&format!(r"{group}\windowmode")).or_else(|| number("windowmode")),
        Some(0 | 1)
    );
    settings.auto_discovery = boolean("mdns").unwrap_or(settings.auto_discovery);
    settings.update_autocheck =
        boolean(r"beamupdates\automatic").unwrap_or(settings.update_autocheck);
    settings.update_autoinstall =
        boolean(r"beamupdates\automaticInstall").unwrap_or(settings.update_autoinstall);
    settings.adaptive_network = boolean("beamAdaptiveNetwork").unwrap_or(settings.adaptive_network);
    settings.software_decoding = number("videodec") == Some(2);
    let swiss = boolean("beamSwissTheme");
    if swiss == Some(true) {
        settings.appearance.style = Style::Swiss;
    }
    settings.appearance.color_mode = match number("beamColorScheme") {
        Some(0) => ColorMode::System,
        Some(1) => ColorMode::Light,
        Some(2) => ColorMode::Dark,
        _ => match boolean("beamLightTheme").or(swiss) {
            Some(true) => ColorMode::Light,
            Some(false) => ColorMode::Dark,
            None => ColorMode::System,
        },
    };
    settings.initialize_profiles();
    let other_group = if full { "modework" } else { "modefull" };
    if let Some(other) = &mut settings.other_options {
        other.clipboard = boolean(&format!(r"{other_group}\beamclipboard"))
            .or_else(|| boolean("beamclipboard"))
            .unwrap_or(false);
    }
    if let Some(mode) = number(&format!(r"{other_group}\windowmode"))
        && let Some(other) = &mut settings.other_options
    {
        other.fullscreen = matches!(mode, 0 | 1);
    }
    settings
}

fn legacy_stream(legacy: &dyn profiles::Settings, full: bool) -> StreamSettings {
    let group = if full { "modefull" } else { "modework" };
    let number = |key: &str| {
        legacy
            .value(&format!(r"{group}\{key}"))
            .ok()
            .flatten()
            .or_else(|| {
                if full {
                    None
                } else {
                    legacy.value(key).ok().flatten()
                }
            })
            .and_then(|value| value.parse::<i32>().ok())
    };
    let mut stream = StreamSettings::default();
    if let (Some(width), Some(height)) = (number("width"), number("height"))
        && supported_mode(&VideoMode {
            width,
            height,
            ..stream.mode()
        })
    {
        stream.width = width;
        stream.height = height;
        stream.stream_profile = StreamProfile::Manual;
    }
    if let Some(fps) = number("fps").filter(|&fps| {
        supported_mode(&VideoMode {
            fps,
            ..stream.mode()
        })
    }) {
        stream.fps = fps;
        stream.stream_profile = StreamProfile::Manual;
    }
    if let Some(kbps) = number("bitrate").filter(|&bitrate_kbps| {
        supported_mode(&VideoMode {
            bitrate_kbps,
            ..stream.mode()
        })
    }) {
        stream.bitrate_kbps = kbps;
        stream.stream_profile = StreamProfile::Manual;
    }
    stream.audio_channels = match number("audiocfg") {
        Some(1) => AudioLayout::Surround51.channels(),
        Some(2) => AudioLayout::Surround71.channels(),
        _ => stream.audio_channels,
    };
    let codec = number("videocfg");
    stream.prefer_hevc = codec == Some(2);
    stream.prefer_av1 = codec == Some(4);
    stream
}

fn load_from(directory: &Path) -> Result<Settings> {
    let reader = File::open(directory.join("session.json"))?.take(4096);
    let mut settings: Settings = serde_json::from_reader(reader)?;
    if !settings.stream.is_supported() {
        settings.stream = StreamSettings::default();
    }
    settings.other_mode = settings.other_mode.filter(|stream| stream.is_supported());
    Ok(settings)
}

pub fn save(settings: Settings) -> Result<()> {
    let directory = client_directory()?;
    let _lock = lock_settings(&directory)?;
    save_to(&directory, settings)
}

#[cfg(feature = "native-ui")]
pub(super) fn edit(update: impl FnOnce(&mut Settings)) -> Result<Settings> {
    let directory = client_directory()?;
    let _lock = lock_settings(&directory)?;
    let mut settings = load()?;
    update(&mut settings);
    save_to(&directory, settings)?;
    Ok(settings)
}

fn lock_settings(directory: &Path) -> Result<fs::File> {
    fs::create_dir_all(directory)?;
    let lock = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(directory.join("session.lock"))?;
    lock.lock()?;
    Ok(lock)
}

fn save_to(directory: &Path, settings: Settings) -> Result<()> {
    let bytes = serde_json::to_vec(&settings)?;
    fs::create_dir_all(directory)?;
    let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
    let temporary = directory.join(format!("session.{}.{stamp}.tmp", std::process::id()));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temporary)?;
    let result = file.write_all(&bytes);
    drop(file);
    let result = result.and_then(|()| fs::rename(&temporary, directory.join("session.json")));
    if result.is_err() {
        let _ = fs::remove_file(&temporary);
    }
    Ok(result?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn legacy_qt_settings_keep_both_profiles_and_exact_bitrates() -> Result<()> {
        let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
        let path =
            std::env::temp_dir().join(format!("beam-legacy-{}-{stamp}.ini", std::process::id()));
        fs::write(
            &path,
            "[General]\nbeammode=0\nwidth=640\nheight=360\nfps=24\nbeamstartaudio=true\n\
             beamviewonly=false\nbeamAdaptiveNetwork=false\nbeamSwissTheme=true\nbeamColorScheme=2\n\
             [beamupdates]\nautomatic=false\nautomaticInstall=false\n\
             [modework]\nwidth=1600\nheight=900\nfps=50\nbitrate=6325\naudiocfg=2\nvideocfg=4\n\
             [modefull]\nwidth=1920\nheight=1080\nfps=90\nbitrate=12345\naudiocfg=1\nvideocfg=2\nwindowmode=1\n",
        )?;
        let settings = profiles::with_settings(Some(&path), |old| Ok(from_legacy(old)));
        fs::remove_file(path)?;
        let mut settings = settings?;
        assert!(settings.stream.is_supported());
        assert_eq!(
            (
                settings.stream.width,
                settings.stream.height,
                settings.stream.fps
            ),
            (1920, 1080, 90)
        );
        assert!(settings.stream.stream_profile == StreamProfile::Manual && settings.full_capture);
        assert_eq!(settings.stream.bitrate_kbps, 12_345);
        assert_eq!(display_mbps(settings.stream.bitrate_kbps), "12.345");
        assert!(settings.audio && !settings.view_only && !settings.adaptive_network);
        assert!(settings.fullscreen);
        assert!(!settings.update_autocheck && !settings.update_autoinstall);
        assert_eq!(settings.stream.audio_layout(), AudioLayout::Surround51);
        assert_eq!(settings.stream.codec(), VideoCodec::Hevc);
        assert!(settings.appearance.style == Style::Swiss);
        assert!(settings.appearance.color_mode == ColorMode::Dark);
        let original = settings;
        settings.switch_mode();
        assert!(!settings.full_capture && settings.stream.is_supported());
        assert_eq!(settings.stream.width, 1600);
        assert_eq!(settings.stream.height, 900);
        assert_eq!(settings.stream.fps, 50);
        assert_eq!(settings.stream.bitrate_kbps, 6325);
        assert_eq!(settings.stream.codec(), VideoCodec::Av1);
        assert_eq!(settings.stream.audio_layout(), AudioLayout::Surround71);
        settings.switch_mode();
        assert!(settings == original);
        Ok(())
    }

    #[test]
    fn selected_video_and_audio_settings_are_passed_to_viewer() {
        let settings = Settings {
            stream: StreamSettings {
                width: 1920,
                height: 1080,
                fps: 120,
                bitrate_kbps: 18_000,
                stream_profile: StreamProfile::Manual,
                audio_channels: AudioLayout::Surround51.channels(),
                prefer_hevc: true,
                ..StreamSettings::default()
            },
            audio: true,
            software_decoding: true,
            view_only: false,
            fullscreen: true,
            ..Settings::default()
        };
        let mut command = Command::new("beam-rust-client");
        settings.append_args(&mut command);
        assert_eq!(
            command.get_args().collect::<Vec<_>>(),
            [
                "--size",
                "1920x1080",
                "--fps",
                "120",
                "--bitrate",
                "18000",
                "--audio",
                "--audio-layout",
                "5.1",
                "--control",
                "--fullscreen",
                "--software-decoding",
                "--codec",
                "hevc"
            ],
        );
        assert!(settings.stream.is_supported());
        assert!(
            !StreamSettings {
                bitrate_kbps: 0,
                ..settings.stream
            }
            .is_supported()
        );
        assert!(
            !StreamSettings {
                bitrate_kbps: 51_000,
                ..settings.stream
            }
            .is_supported()
        );
    }

    #[test]
    fn stored_settings_can_be_reloaded_and_replaced() -> Result<()> {
        let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
        let directory =
            std::env::temp_dir().join(format!("beam-settings-test-{}-{stamp}", std::process::id()));
        let defaults = Settings::default();
        let mut changed = Settings {
            stream: StreamSettings {
                fps: 90,
                bitrate_kbps: 25_125,
                audio_channels: AudioLayout::Surround71.channels(),
                ..defaults.stream
            },
            audio: true,
            update_autoinstall: true,
            ..defaults
        };
        changed.switch_mode();
        changed.stream.fps = 60;
        fs::create_dir(&directory)?;
        let result = (|| -> Result<_> {
            save_to(&directory, defaults)?;
            let first = load_from(&directory)?;
            save_to(&directory, changed)?;
            let second = load_from(&directory)?;
            Ok((first, second))
        })();
        let _ = fs::remove_file(directory.join("session.json"));
        let _ = fs::remove_dir(directory);
        let (first, second) = result?;
        assert!(first == defaults && second == changed);
        Ok(())
    }

    #[test]
    fn previous_settings_keep_audio_enabled_and_default_to_stereo() {
        let mut settings: Settings = serde_json::from_str(
            r#"{"audio":true,"width":1280,"height":720,"fps":30,"bitrate_mbps":6.325,"full_capture":true}"#,
        ).unwrap();
        assert!(settings.stream.stream_profile == StreamProfile::Manual);
        assert!(Settings::default().stream.stream_profile == StreamProfile::Auto);
        assert_eq!(settings.stream.audio_layout(), AudioLayout::Stereo);
        assert!(settings.audio());
        assert!(settings.full_capture);
        assert_eq!(settings.stream.bitrate_kbps, 6325);
        let initial_mode = settings.stream.mode();
        settings.switch_mode();
        assert!(!settings.full_capture);
        assert!(settings.stream.mode() == initial_mode);
        let json = serde_json::to_value(settings).unwrap();
        assert_eq!(json["fps"], 30);
        assert_eq!(json["other_mode"]["fps"], 30);
    }
}
