use std::ptr;

use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::InvalidateRect,
    UI::{
        Input::KeyboardAndMouse::{
            GetCapture, ReleaseCapture, SetCapture, SetFocus, VK_END, VK_HOME, VK_LEFT, VK_RIGHT,
        },
        Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass},
        WindowsAndMessaging::*,
    },
};

use super::{
    ADAPTIVE_NETWORK, APP_TAB, AUDIO, AUDIO_LAYOUT, AUDIO_LAYOUT_LABEL, AUTO_DISCOVERY,
    BEAM_BUTTON_VISIBLE, BITRATE, BITRATE_LABEL, BITRATE_TRACK, CODEC, CODEC_LABEL, COLOR_MODE,
    COLOR_MODE_LABEL, CONNECT_STOP, DECODER, DECODER_LABEL, DRAW_COLOR, DRAW_COLOR_LABEL,
    DRAW_ERASER, DRAW_LIFETIME, DRAW_LIFETIME_LABEL, DRAW_OPACITY, DRAW_OPACITY_LABEL, DRAW_TAB,
    DRAW_WIDTH, DRAW_WIDTH_LABEL, FPS_LABEL, FRAMERATE, INPUT_TAB, MODE, NETWORK_TAB,
    OPACITY_TRACK, OPEN, OVERLAY_OPACITY, OVERLAY_OPACITY_LABEL, OVERLAY_RESET_POSITION,
    OVERLAY_SCALE, OVERLAY_SCALE_LABEL, OVERLAY_TAB, PIP, PREFERENCE_BACK, PREFERENCE_DESCRIPTION,
    PREFERENCE_PAGES, PREFERENCE_PROFILE, PREFERENCE_SECTION, PREFERENCE_TITLE, PREFERENCE_VERSION,
    RESOLUTION, RESOLUTION_LABEL, SCALE_TRACK, SESSION_TAB, SOUND_TAB, STATUS, STRETCH,
    THEME_STYLE, THEME_STYLE_LABEL, UPDATE_AUTOCHECK, UPDATE_AUTOINSTALL, UPDATES, VIDEO_TAB,
    VIEW_ONLY, layout, theme,
};

const SIDEBAR_BREAKPOINT: i32 = 800;
const SIDEBAR: i32 = 170;

pub struct PageLayout {
    pub width: i32,
    pub height: i32,
    pub header: i32,
    pub left: i32,
    pub content: i32,
    pub body_width: i32,
    pub body: i32,
    pub footer: i32,
    pub narrow: bool,
}

impl PageLayout {
    pub fn from_window(window: HWND) -> Self {
        let dpi = layout::dpi(window);
        let mut area = RECT::default();
        unsafe { GetClientRect(window, &mut area) };
        Self::new(
            (area.right * 96 + dpi / 2) / dpi,
            (area.bottom * 96 + dpi / 2) / dpi,
            theme::swiss(),
        )
    }

    pub(super) fn new(width: i32, height: i32, swiss: bool) -> Self {
        let narrow = width < SIDEBAR_BREAKPOINT;
        let outer = width.min(1104);
        let left = (width - outer) / 2 + 12;
        let content = left + if narrow { 0 } else { SIDEBAR + 14 };
        let header = if swiss { 64 } else { 58 };
        Self {
            width,
            height,
            header,
            left,
            content,
            body_width: (width - left - content).min(760),
            body: header + if narrow { 122 } else { 113 },
            footer: height - 50,
            narrow,
        }
    }

    pub fn card(&self, page: i32) -> [i32; 4] {
        let height = match page {
            VIDEO_TAB if self.secondary_card(page).is_some() => 224,
            VIDEO_TAB => 244,
            SOUND_TAB => 117,
            INPUT_TAB => 87,
            SESSION_TAB => 135,
            OVERLAY_TAB => 217,
            DRAW_TAB => 216,
            NETWORK_TAB => 172,
            APP_TAB => 214,
            _ => 87,
        };
        [self.content, self.body, self.body_width, height]
    }

    pub fn secondary_card(&self, page: i32) -> Option<[i32; 4]> {
        (page == VIDEO_TAB && self.body + 350 <= self.footer).then_some([
            self.content,
            self.body + 236,
            self.body_width,
            114,
        ])
    }

    pub fn card_title(page: i32) -> &'static str {
        match page {
            VIDEO_TAB => "Качество потока",
            SOUND_TAB => "Воспроизведение звука",
            INPUT_TAB => "Управление компьютером",
            SESSION_TAB => "Экран и BeamPiP",
            OVERLAY_TAB => "Кнопка Beam",
            DRAW_TAB => "Кисть",
            NETWORK_TAB => "Обнаружение и Beam Connect",
            APP_TAB => "Оформление и обновления",
            _ => "",
        }
    }

    pub fn rect(&self, control: i32, page: i32) -> Option<[i32; 4]> {
        let [x, y, w, _] = self.card(page);
        let [x, w] = [x + 14, w - 28];
        let half = (w - 10) / 2;
        let col = |right: bool, top: i32, height: i32| {
            [x + i32::from(right) * (half + 10), y + top, half, height]
        };
        let row = |top: i32, height: i32| [x, y + top, w, height];
        let brush_number = |right: bool, top: i32| {
            let [x, y, width, height] = col(right, top, 26);
            [x, y, width.min(148), height]
        };
        let section = self.header + 50;
        if let Some([_, top, _, _]) = self.secondary_card(page) {
            let third = (w - 20) / 3;
            let block = |column: i32, offset: i32, height: i32| {
                [x + column * (third + 10), top + offset, third, height]
            };
            match control {
                RESOLUTION_LABEL => return Some(col(false, 67, 18)),
                FPS_LABEL => return Some(col(true, 67, 18)),
                RESOLUTION => return Some(col(false, 90, 34)),
                FRAMERATE => return Some(col(true, 90, 34)),
                BITRATE_LABEL => return Some(row(139, 20)),
                BITRATE => return Some([x + w - 76, y + 168, 76, 29]),
                BITRATE_TRACK => return Some([x, y + 168, w - 92, 29]),
                DECODER_LABEL => return Some(block(0, 40, 18)),
                CODEC_LABEL => return Some(block(1, 40, 18)),
                DECODER => return Some(block(0, 63, 34)),
                CODEC => return Some(block(1, 63, 34)),
                _ => {}
            }
        }
        let result = match control {
            PREFERENCE_BACK => [12, (self.header - 38) / 2, 38, 38],
            PREFERENCE_VERSION => [self.width - 128, 0, 76, self.header],
            PREFERENCE_PROFILE => [self.left, self.header + 12, 57, 26],
            MODE => [self.left + 57, self.header + 12, 128, 26],
            PREFERENCE_SECTION if self.narrow => [self.left, section, self.body_width, 36],
            PREFERENCE_TITLE if !self.narrow => [self.content, section, self.body_width, 34],
            PREFERENCE_DESCRIPTION => [self.content, self.body - 26, self.body_width, 20],
            STATUS => [
                self.left,
                self.footer,
                (self.width - self.left - 242).max(64),
                48,
            ],
            IDCANCEL => [self.width - 218, self.footer + 8, 92, 34],
            IDOK => [self.width - 118, self.footer + 8, 106, 34],
            id if PREFERENCE_PAGES.iter().any(|entry| entry.id == id) && !self.narrow => {
                let index = PREFERENCE_PAGES.iter().position(|entry| entry.id == id)? as i32;
                let spacing =
                    ((self.footer - section) / PREFERENCE_PAGES.len() as i32).clamp(34, 42);
                [self.left, section + index * spacing, SIDEBAR, spacing - 4]
            }
            RESOLUTION_LABEL => col(false, 44, 18),
            RESOLUTION => col(false, 66, 34),
            FPS_LABEL => col(true, 44, 18),
            FRAMERATE => col(true, 66, 34),
            BITRATE_LABEL => [x, y + 109, half - 68, 20],
            BITRATE => [x + half - 62, y + 108, 62, 24],
            BITRATE_TRACK => col(false, 137, 27),
            DECODER_LABEL => col(false, 174, 18),
            DECODER => col(false, 196, 34),
            CODEC_LABEL => col(true, 174, 18),
            CODEC => col(true, 196, 34),
            AUDIO => col(false, 56, 38),
            AUDIO_LAYOUT_LABEL => col(true, 44, 18),
            AUDIO_LAYOUT => col(true, 66, 34),
            VIEW_ONLY | PIP => row(41, 38),
            super::FULLSCREEN => row(85, 38),
            STRETCH => row(129, 38),
            BEAM_BUTTON_VISIBLE => row(42, 38),
            DRAW_WIDTH_LABEL => col(false, 45, 18),
            DRAW_LIFETIME_LABEL => col(true, 45, 18),
            DRAW_WIDTH => brush_number(false, 70),
            DRAW_LIFETIME => brush_number(true, 70),
            DRAW_COLOR_LABEL => col(false, 116, 18),
            DRAW_COLOR => col(false, 138, 32),
            DRAW_OPACITY_LABEL => col(true, 116, 18),
            DRAW_OPACITY => brush_number(true, 141),
            DRAW_ERASER => col(false, 176, 34),
            OVERLAY_SCALE_LABEL => [x, y + 109, half - 60, 18],
            OVERLAY_SCALE => [x + half - 54, y + 106, 54, 25],
            SCALE_TRACK => col(false, 137, 29),
            OVERLAY_OPACITY_LABEL => [x + half + 10, y + 109, half - 60, 18],
            OVERLAY_OPACITY => [x + w - 54, y + 106, 54, 25],
            OPACITY_TRACK => col(true, 137, 29),
            OVERLAY_RESET_POSITION => col(false, 176, 34),
            ADAPTIVE_NETWORK => row(41, 38),
            AUTO_DISCOVERY => row(82, 38),
            CONNECT_STOP => col(false, 124, 34),
            THEME_STYLE_LABEL => col(false, 44, 18),
            THEME_STYLE => col(false, 66, 34),
            COLOR_MODE_LABEL => col(true, 44, 18),
            COLOR_MODE => col(true, 66, 34),
            UPDATE_AUTOCHECK => row(105, 33),
            UPDATE_AUTOINSTALL => row(140, 33),
            OPEN => col(false, 174, 32),
            UPDATES => col(true, 174, 32),
            _ => return None,
        };
        Some(result)
    }
}

pub fn fit_owner(window: HWND, owner: HWND) {
    let mut rect = RECT::default();
    if unsafe { GetWindowRect(owner, &mut rect) } != 0 {
        unsafe {
            SetWindowPos(
                window,
                ptr::null_mut(),
                rect.left,
                rect.top,
                rect.right - rect.left,
                rect.bottom - rect.top,
                SWP_NOZORDER | SWP_NOACTIVATE,
            );
        }
    }
}

pub fn arrange(window: HWND, page: i32) {
    let metrics = PageLayout::from_window(window);
    let dpi = layout::dpi(window);
    for (id, _) in [
        (PREFERENCE_PROFILE, 0),
        (PREFERENCE_BACK, 0),
        (PREFERENCE_TITLE, 0),
        (PREFERENCE_DESCRIPTION, 0),
        (MODE, 0),
        (PREFERENCE_VERSION, 0),
        (PREFERENCE_SECTION, 0),
        (STATUS, 0),
        (IDCANCEL, 0),
        (IDOK, 0),
    ]
    .into_iter()
    .chain(PREFERENCE_PAGES.iter().map(|section| (section.id, 0)))
    .chain(
        PREFERENCE_PAGES
            .iter()
            .flat_map(|section| section.controls.iter().map(move |&id| (id, section.id))),
    ) {
        if let Some([x, y, w, h]) = metrics.rect(id, page) {
            let px = |value| layout::scale(value, dpi);
            unsafe {
                let control = GetDlgItem(window, id);
                let bottom = if super::PREFERENCE_COMBOS.contains(&id) || id == PREFERENCE_SECTION {
                    h + 190
                } else {
                    h
                };
                MoveWindow(
                    control,
                    px(x),
                    px(y),
                    px(x + w) - px(x),
                    px(y + bottom) - px(y),
                    0,
                );
            }
        }
    }
    for id in [PREFERENCE_TITLE, PREFERENCE_SECTION]
        .into_iter()
        .chain(PREFERENCE_PAGES.iter().map(|entry| entry.id))
    {
        super::show(window, id, metrics.rect(id, page).is_some());
    }
    unsafe { InvalidateRect(window, ptr::null(), 1) };
}

pub fn active_page(window: HWND) -> i32 {
    PREFERENCE_PAGES
        .iter()
        .find(|entry| super::preferences_page_active(window, entry.id) == Some(true))
        .map_or(VIDEO_TAB, |entry| entry.id)
}

pub fn is_group_control(id: i32) -> bool {
    PREFERENCE_PAGES
        .iter()
        .any(|page| page.controls.contains(&id))
}

#[derive(Clone, Copy)]
pub struct Slider {
    id: i32,
    field: i32,
    low: i32,
    high: i32,
    step: i32,
}

const SLIDERS: [Slider; 3] = [
    Slider {
        id: BITRATE_TRACK,
        field: BITRATE,
        low: 1000,
        high: 50_000,
        step: 500,
    },
    Slider {
        id: SCALE_TRACK,
        field: OVERLAY_SCALE,
        low: 75,
        high: 125,
        step: 1,
    },
    Slider {
        id: OPACITY_TRACK,
        field: OVERLAY_OPACITY,
        low: 45,
        high: 100,
        step: 1,
    },
];

impl Slider {
    fn value(self, window: HWND) -> i32 {
        let factor = if self.field == BITRATE { 1000.0 } else { 1.0 };
        let text = super::field_text(window, self.field, 12).replace(',', ".");
        (text
            .parse::<f64>()
            .map_or(f64::from(self.low), |value| value * factor)
            .round() as i32)
            .clamp(self.low, self.high)
    }

    pub fn fraction(self, window: HWND) -> f32 {
        (self.value(window) - self.low) as f32 / (self.high - self.low) as f32
    }

    fn set(self, window: HWND, value: i32) {
        let value = value.clamp(self.low, self.high);
        let text = if self.field == BITRATE {
            super::preferences::display_mbps(value)
        } else {
            value.to_string()
        };
        super::label(window, self.field, &text);
    }

    fn from_pointer(self, window: HWND, control: HWND, x: i32) {
        let mut area = RECT::default();
        unsafe { GetClientRect(control, &mut area) };
        let inset = layout::scale(8, layout::dpi(window));
        let target = (x - inset).clamp(0, (area.right - 2 * inset).max(0)) as f32
            / (area.right - 2 * inset).max(1) as f32;
        let steps = (((self.high - self.low) as f32 * target) / self.step as f32).round() as i32;
        self.set(window, self.low + steps * self.step);
    }
}

pub fn slider(id: i32) -> Option<Slider> {
    SLIDERS.into_iter().find(|slider| slider.id == id)
}

pub fn redraw_slider(window: HWND, field: i32) {
    if let Some(slider) = SLIDERS.into_iter().find(|entry| entry.field == field) {
        unsafe { InvalidateRect(GetDlgItem(window, slider.id), ptr::null(), 0) };
    }
}

pub fn install_sliders(window: HWND) {
    for slider in SLIDERS {
        unsafe { SetWindowSubclass(GetDlgItem(window, slider.id), Some(slider_proc), 1, 0) };
    }
}

unsafe extern "system" fn slider_proc(
    control: HWND,
    message: u32,
    wparam: usize,
    lparam: isize,
    id: usize,
    _: usize,
) -> isize {
    let owner = unsafe { GetParent(control) };
    let Some(slider) = slider(unsafe { GetDlgCtrlID(control) }) else {
        return unsafe { DefSubclassProc(control, message, wparam, lparam) };
    };
    match message {
        WM_LBUTTONDOWN => unsafe {
            SetFocus(control);
            SetCapture(control);
            slider.from_pointer(owner, control, lparam as i16 as i32);
            return 0;
        },
        WM_MOUSEMOVE | WM_LBUTTONUP if unsafe { GetCapture() } == control => {
            slider.from_pointer(owner, control, lparam as i16 as i32);
            if message == WM_LBUTTONUP {
                unsafe { ReleaseCapture() };
            }
            return 0;
        }
        WM_GETDLGCODE if matches!(wparam as u16, VK_LEFT | VK_RIGHT | VK_HOME | VK_END) => {
            return DLGC_WANTARROWS as isize;
        }
        WM_KEYDOWN => {
            let value = match wparam as u16 {
                VK_LEFT => slider.value(owner) - slider.step,
                VK_RIGHT => slider.value(owner) + slider.step,
                VK_HOME => slider.low,
                VK_END => slider.high,
                _ => return unsafe { DefSubclassProc(control, message, wparam, lparam) },
            };
            slider.set(owner, value);
            return 0;
        }
        WM_NCDESTROY => unsafe {
            RemoveWindowSubclass(control, Some(slider_proc), id);
        },
        _ => {}
    }
    unsafe { DefSubclassProc(control, message, wparam, lparam) }
}
