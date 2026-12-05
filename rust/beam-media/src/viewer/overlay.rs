use std::ffi::c_void;

use super::{
    REDRAW,
    drawing::{Brush, InkMark},
    input::{BUTTON, DOWN, Event, FOCUS_LOST, KEY, MOTION, REPEAT, SHORTCUT_MODIFIERS, WHEEL},
    toast::{Motion, Tone},
};

#[derive(Clone, Copy)]
pub struct OverlaySettings {
    pub x: f32,
    pub y: f32,
    pub scale: u8,
    pub opacity: u8,
    pub classic_visible: bool,
    pub system_keys: Option<bool>,
    pub mode_toasts: bool,
    pub stretch: bool,
    pub brush: Brush,
}

impl Default for OverlaySettings {
    fn default() -> Self {
        Self {
            x: 0.0,
            y: 0.0,
            scale: 100,
            opacity: 88,
            classic_visible: true,
            system_keys: None,
            mode_toasts: true,
            stretch: false,
            brush: Brush::default(),
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Action {
    None,
    Toggle,
    Open(Page),
    Screen(u8, bool),
    Volume(u8),
    VolumeSlider,
    Mute,
    Control,
    Cursor,
    SecureAttention,
    DrawingToggle,
    Fullscreen,
    Stretch,
    Close,
    Scale(u8),
    Opacity(u8),
    ClassicVisible,
    Reset,
    Preview(u8),
    ClosePreview,
    Eraser,
    BrushColor,
    BrushWidth,
    BrushOpacity,
    BrushLifetime,
    ClearDrawing,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Page {
    Closed,
    Main,
    Screens,
    Windows,
    Settings,
    Disconnect,
    Stats,
    Appearance,
    Previews,
    Drawing,
    WindowMode,
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Rect {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
}

impl Rect {
    fn contains(self, x: f32, y: f32) -> bool {
        x >= self.x && y >= self.y && x < self.x + self.w && y < self.y + self.h
    }
}

struct Cell {
    rect: Rect,
    label: String,
    action: Action,
    accent: bool,
}

#[repr(C)]
struct NativeCell {
    rect: Rect,
    text: *const u16,
    style: u32,
}

unsafe extern "C" {
    fn beam_window_overlay(
        window: *mut c_void,
        items: *const NativeCell,
        count: usize,
        ink: *const InkMark,
        ink_count: usize,
        logo: *const u8,
        logo_bytes: usize,
    );
}

struct Drag {
    pointer: [f32; 2],
    origin: [f32; 2],
    moved: bool,
}

pub(super) struct Overlay {
    settings: OverlaySettings,
    width: f32,
    height: f32,
    displays: Vec<u8>,
    separate: bool,
    pub allow_external_windows: bool,
    audio: bool,
    volume: u8,
    can_control: bool,
    control: bool,
    shown: bool,
    page: Page,
    cells: Vec<Cell>,
    hover: Option<usize>,
    press: Option<Action>,
    drag: Option<Drag>,
    pub action: Option<Action>,
    pub changed: bool,
    pub enabled: bool,
    profile: String,
    stats: Option<[String; 8]>,
    drawing_allowed: bool,
    drawing_enabled: bool,
    pub work_palette: bool,
    cursor_capture: bool,
    preview_active: bool,
    previous_volume: u8,
    popup: Option<Rect>,
    heading: Option<(Rect, String)>,
    slider: Option<Rect>,
}

impl Overlay {
    pub fn new(
        settings: OverlaySettings,
        width: i32,
        height: i32,
        displays: Vec<u8>,
        separate: bool,
        audio: bool,
        volume: u8,
        can_control: bool,
        control: bool,
        enabled: bool,
        drawing_allowed: bool,
        profile: String,
    ) -> Self {
        let settings = OverlaySettings {
            x: if settings.x.is_finite() {
                settings.x.clamp(0.0, 1.0)
            } else {
                0.0
            },
            y: if settings.y.is_finite() {
                settings.y.clamp(0.0, 1.0)
            } else {
                0.0
            },
            scale: settings.scale.clamp(75, 125),
            opacity: settings.opacity.clamp(45, 100),
            brush: settings.brush.validated(),
            ..settings
        };
        let mut overlay = Self {
            settings,
            width: width as f32,
            height: height as f32,
            displays,
            separate,
            audio,
            volume,
            can_control,
            control,
            shown: enabled && settings.classic_visible,
            page: Page::Closed,
            cells: Vec::new(),
            hover: None,
            press: None,
            drag: None,
            action: None,
            changed: false,
            enabled,
            profile,
            stats: None,
            drawing_allowed,
            drawing_enabled: drawing_allowed,
            work_palette: false,
            cursor_capture: false,
            preview_active: false,
            previous_volume: 100,
            popup: None,
            heading: None,
            allow_external_windows: true,
            slider: None,
        };
        overlay.layout();
        overlay
    }

    pub fn settings(&self) -> OverlaySettings {
        self.settings
    }
    pub fn volume(&self) -> u8 {
        self.volume
    }

    pub fn set_volume(&mut self, volume: u8) {
        self.volume = volume;
        if volume > 0 {
            self.previous_volume = volume;
        }
        self.layout();
    }
    pub fn set_control(&mut self, control: bool) {
        self.control = control;
        self.layout();
    }
    pub fn set_preview(&mut self, active: bool) {
        if self.preview_active != active {
            self.preview_active = active;
            self.layout();
        }
    }
    pub fn blocks_gamepad(&self) -> bool {
        self.is_open() && self.page != Page::Stats
    }

    pub fn shows_stats(&self) -> bool {
        self.shown && self.page == Page::Stats
    }

    pub fn set_stats(&mut self, stats: [String; 8]) -> bool {
        if self.stats.as_ref() == Some(&stats) {
            return false;
        }
        self.stats = Some(stats);
        self.layout();
        true
    }

    pub fn handle(&mut self, event: &Event) -> Option<i32> {
        if !self.enabled {
            return None;
        }
        let mut scaled = *event;
        if event.width > 0 && event.height > 0 {
            scaled.x *= self.width / event.width as f32;
            scaled.y *= self.height / event.height as f32;
        }
        let event = &scaled;
        if event.kind == KEY {
            let shortcut = event.modifiers & SHORTCUT_MODIFIERS == SHORTCUT_MODIFIERS;
            let first_down = event.flags & (DOWN | REPEAT) == DOWN;
            if first_down && event.code == 5 && shortcut {
                self.toggle();
                return Some(REDRAW);
            }
            if first_down && event.code == 22 && shortcut {
                self.shown = true;
                if self.page == Page::Stats {
                    self.hide();
                } else {
                    self.page = Page::Stats;
                    self.layout();
                }
                return Some(REDRAW);
            }
            if self.is_open() {
                if first_down && event.code == 41 {
                    self.hide();
                    return Some(REDRAW);
                }
                if !shortcut && self.page != Page::Stats {
                    return Some(0);
                }
            }
            return None;
        }
        if event.kind == FOCUS_LOST {
            if self.is_open() {
                self.hide();
            }
            self.press = None;
            self.drag = None;
            return None;
        }
        if !matches!(event.kind, BUTTON | MOTION | WHEEL) {
            return None;
        }
        let selected = self
            .cells
            .iter()
            .position(|cell| cell.rect.contains(event.x, event.y));
        let over_surface = self
            .popup
            .is_some_and(|rect| rect.contains(event.x, event.y));
        if self.press == Some(Action::VolumeSlider) && matches!(event.kind, MOTION | BUTTON) {
            if let Some(slider) = self.slider {
                let inset = slider.w / 14.0;
                let normalized =
                    ((event.x - slider.x - inset) / (slider.w - inset * 2.0)).clamp(0.0, 1.0);
                let value = (normalized * 100.0).round() as u8;
                self.action = (value != self.volume).then_some(Action::Volume(value));
            }
            if event.kind == BUTTON && event.code == 1 && event.flags & DOWN == 0 {
                self.press = None;
            }
            return Some(REDRAW);
        }
        if event.kind == MOTION {
            if let Some(drag) = &mut self.drag {
                let dx = event.x - drag.pointer[0];
                let dy = event.y - drag.pointer[1];
                if dx.abs().max(dy.abs()) > 4.0 {
                    drag.moved = true;
                }
                if drag.moved {
                    let origin = drag.origin;
                    let [w, h] = self.travel();
                    self.settings.x = ((origin[0] * w + dx) / w).clamp(0.0, 1.0);
                    self.settings.y = ((origin[1] * h + dy) / h).clamp(0.0, 1.0);
                    self.layout();
                }
                return Some(REDRAW);
            }
            let redraw = self.hover != selected;
            self.hover = selected;
            return if redraw || selected.is_some() || over_surface || self.blocks_gamepad() {
                Some(if redraw { REDRAW } else { 0 })
            } else {
                None
            };
        }
        if event.kind == WHEEL || event.code != 1 {
            return (selected.is_some() || over_surface || self.blocks_gamepad()).then_some(0);
        }
        if event.flags & DOWN != 0 {
            if let Some(index) = selected {
                let action = self.cells[index].action;
                self.press = Some(action);
                if action == Action::VolumeSlider
                    && let Some(slider) = self.slider
                {
                    let inset = slider.w / 14.0;
                    let normalized =
                        ((event.x - slider.x - inset) / (slider.w - inset * 2.0)).clamp(0.0, 1.0);
                    self.action = Some(Action::Volume((normalized * 100.0).round() as u8));
                    return Some(REDRAW);
                }
                if action == Action::Toggle {
                    self.drag = Some(Drag {
                        pointer: [event.x, event.y],
                        origin: [self.settings.x, self.settings.y],
                        moved: false,
                    });
                }
                return Some(0);
            }
            if over_surface {
                self.press = Some(Action::None);
                return Some(0);
            }
            if self.blocks_gamepad() {
                self.press = Some(Action::None);
                self.hide();
                return Some(REDRAW);
            }
            return None;
        }
        if let Some(pressed) = self.press.take() {
            if self.drag.take().is_some_and(|drag| drag.moved) {
                self.changed = true;
            } else if selected.is_some_and(|index| self.cells[index].action == pressed) {
                self.invoke(pressed);
            }
            return Some(REDRAW);
        }
        (selected.is_some() || over_surface || self.blocks_gamepad()).then_some(0)
    }

    fn is_open(&self) -> bool {
        self.shown && self.page != Page::Closed
    }

    fn hide(&mut self) {
        self.shown = self.settings.classic_visible;
        self.page = Page::Closed;
        self.layout();
    }

    fn toggle(&mut self) {
        if self.is_open() {
            self.hide();
        } else {
            self.shown = true;
            self.page = Page::Main;
            self.layout();
        }
    }

    fn invoke(&mut self, action: Action) {
        match action {
            Action::None | Action::VolumeSlider => {}
            Action::Toggle => self.toggle(),
            Action::Open(page) => {
                self.page = page;
                self.layout();
            }
            Action::Mute if self.audio => {
                self.action = Some(Action::Volume(if self.volume == 0 {
                    self.previous_volume
                } else {
                    0
                }));
            }
            Action::Mute => {}
            Action::Scale(percent) => {
                self.settings.scale = percent;
                self.changed = true;
                self.layout();
            }
            Action::Opacity(percent) => {
                self.settings.opacity = percent;
                self.changed = true;
                self.layout();
            }
            Action::ClassicVisible => {
                self.settings.classic_visible = !self.settings.classic_visible;
                self.changed = true;
                self.hide();
            }
            Action::Reset => {
                let defaults = OverlaySettings::default();
                self.settings = OverlaySettings {
                    brush: self.settings.brush,
                    stretch: self.settings.stretch,
                    system_keys: self.settings.system_keys,
                    mode_toasts: self.settings.mode_toasts,
                    ..defaults
                };
                self.changed = true;
                self.layout();
            }
            Action::Screen(_, _)
            | Action::Fullscreen
            | Action::Control
            | Action::SecureAttention
            | Action::Cursor
            | Action::DrawingToggle
            | Action::Close
            | Action::Preview(_)
            | Action::ClosePreview => {
                self.action = Some(action);
                self.hide();
            }
            Action::Eraser
            | Action::BrushColor
            | Action::BrushWidth
            | Action::BrushOpacity
            | Action::BrushLifetime => {
                let brush = &mut self.settings.brush;
                match action {
                    Action::Eraser => brush.eraser = !brush.eraser,
                    Action::BrushColor => {
                        let index = Brush::COLORS
                            .iter()
                            .position(|(color, _)| *color == brush.color);
                        brush.color =
                            Brush::COLORS[index.map_or(0, |i| (i + 1) % Brush::COLORS.len())].0;
                    }
                    Action::BrushWidth => brush.width = next(brush.width, &[2, 4, 8, 12]),
                    Action::BrushOpacity => brush.opacity = next(brush.opacity, &[25, 50, 75, 100]),
                    Action::BrushLifetime => {
                        brush.lifetime = next(brush.lifetime, &[1, 3, 5, 10, 20, 30, 60])
                    }
                    _ => unreachable!(),
                }
                self.changed = true;
                self.layout();
            }
            Action::ClearDrawing => self.action = Some(action),
            Action::Volume(_) => self.action = Some(action),
            Action::Stretch => self.action = Some(action),
        }
    }

    pub fn set_stretch(&mut self, stretch: bool) {
        self.settings.stretch = stretch;
        self.changed = true;
        self.layout();
    }

    pub fn set_surface(&mut self, [width, height]: [f32; 2]) -> bool {
        if width <= 0.0 || height <= 0.0 || (self.width == width && self.height == height) {
            return false;
        }
        self.width = width;
        self.height = height;
        self.layout();
        true
    }

    pub fn set_cursor_capture(&mut self, active: bool) {
        self.cursor_capture = active;
        self.layout();
    }

    pub fn set_drawing_enabled(&mut self, active: bool) {
        self.drawing_enabled = active;
        self.layout();
    }

    pub fn surface(&self) -> [f32; 2] {
        [self.width, self.height]
    }

    fn scale(&self) -> f32 {
        let fit = (self.width / 365.0).min(self.height / 550.0);
        (f32::from(self.settings.scale) / 100.0).min(fit)
    }

    fn travel(&self) -> [f32; 2] {
        let size = 68.0 * self.scale();
        [(self.width - size).max(1.0), (self.height - size).max(1.0)]
    }

    fn layout(&mut self) {
        self.cells.clear();
        self.hover = None;
        self.popup = None;
        self.heading = None;
        self.slider = None;
        if !self.shown {
            return;
        }
        let scale = self.scale();
        let [w, h] = self.travel();
        let x = 10.0 * scale + self.settings.x * w;
        let y = 10.0 * scale + self.settings.y * h;
        let button = 48.0 * scale;
        self.cells.push(Cell {
            rect: Rect {
                x,
                y,
                w: button,
                h: button,
            },
            label: String::new(),
            action: Action::Toggle,
            accent: self.is_open(),
        });
        let back = Action::Open(Page::Main);
        let mut rows: Vec<(String, Action, bool)> = Vec::new();
        let mut row = |label: &str, action, accent| rows.push((label.to_owned(), action, accent));
        match self.page {
            Page::Closed => {}
            Page::Main => {
                if self.can_control {
                    row(
                        if self.control {
                            "Только просмотр"
                        } else {
                            "Включить управление"
                        },
                        Action::Control,
                        !self.control,
                    );
                }
                if self.can_control && self.control {
                    row("Отправить Ctrl+Alt+Del", Action::SecureAttention, false);
                    row(
                        if self.cursor_capture {
                            "Освободить курсор"
                        } else {
                            "Захватить курсор"
                        },
                        Action::Cursor,
                        self.cursor_capture,
                    );
                }
                if self.audio {
                    row(
                        &format!("Громкость сеанса · {}%", self.volume),
                        Action::VolumeSlider,
                        false,
                    );
                    row(
                        if self.volume == 0 {
                            "Включить звук"
                        } else {
                            "Выключить звук"
                        },
                        Action::Mute,
                        false,
                    );
                }
                row("Экраны", Action::Open(Page::Screens), false);
                if self.separate {
                    row("BeamPiP", Action::Open(Page::Previews), self.preview_active);
                }
                row("Режим окна", Action::Open(Page::WindowMode), false);
                if self.drawing_allowed {
                    row("Рисование", Action::Open(Page::Drawing), false);
                }
                row("Статистика", Action::Open(Page::Stats), false);
                row("Кнопка Beam", Action::Open(Page::Settings), false);
                row("Отключиться", Action::Open(Page::Disconnect), false);
            }
            Page::Screens | Page::Windows => {
                for &number in self.displays.iter().take(9) {
                    row(
                        &format!("Экран {number}"),
                        Action::Screen(number, self.page == Page::Windows),
                        false,
                    );
                }
                if self.separate && self.allow_external_windows && self.page == Page::Screens {
                    row("Отдельное окно", Action::Open(Page::Windows), false);
                    row("BeamPiP", Action::Open(Page::Previews), false);
                }
                row(
                    "Назад",
                    if self.page == Page::Windows {
                        Action::Open(Page::Screens)
                    } else {
                        back
                    },
                    false,
                );
            }
            Page::WindowMode => {
                row(
                    "На весь экран · Ctrl+Alt+Shift+X",
                    Action::Fullscreen,
                    false,
                );
                row(
                    "Растянуть изображение",
                    Action::Stretch,
                    self.settings.stretch,
                );
                row("Назад", back, false);
            }
            Page::Settings => {
                row("Внешний вид", Action::Open(Page::Appearance), false);
                row("Меню Beam · Ctrl+Alt+Shift+B", Action::None, false);
                if self.can_control {
                    row("Ввод · Ctrl+Alt+Shift+O", Action::None, false);
                }
                row("Назад", back, false);
            }
            Page::Disconnect => {
                row("Завершить сеанс", Action::Close, true);
                row("Отмена", back, false);
            }
            Page::Stats => {
                row(&self.profile, Action::None, false);
                if let Some(stats) = &self.stats {
                    for text in stats {
                        row(text, Action::None, false);
                    }
                } else {
                    row("Ожидание измерений…", Action::None, false);
                }
                row("Назад", back, false);
            }
            Page::Appearance => {
                for percent in [75, 100, 125] {
                    row(
                        &format!("Размер {percent}%"),
                        Action::Scale(percent),
                        percent == self.settings.scale,
                    );
                }
                for percent in [55, 75, 100] {
                    row(
                        &format!("Непрозрачность {percent}%"),
                        Action::Opacity(percent),
                        percent == self.settings.opacity,
                    );
                }
                row(
                    if self.settings.classic_visible {
                        "Скрыть кнопку Beam"
                    } else {
                        "Показывать кнопку Beam"
                    },
                    Action::ClassicVisible,
                    false,
                );
                row("Сбросить оформление", Action::Reset, false);
                row("Назад", Action::Open(Page::Settings), false);
            }
            Page::Previews => {
                for &number in self.displays.iter().take(9) {
                    row(&format!("Экран {number}"), Action::Preview(number), false);
                }
                row("Закрыть BeamPiP", Action::ClosePreview, false);
                row("Назад", Action::Open(Page::Screens), false);
            }
            Page::Drawing => {
                row(
                    if self.drawing_enabled {
                        "Выключить рисование"
                    } else {
                        "Включить рисование"
                    },
                    Action::DrawingToggle,
                    self.drawing_enabled,
                );
                let brush = self.settings.brush;
                row("Ctrl + левая кнопка мыши", Action::None, false);
                row(
                    if brush.eraser {
                        "Инструмент: ластик"
                    } else {
                        "Инструмент: карандаш"
                    },
                    Action::Eraser,
                    brush.eraser,
                );
                let color = Brush::COLORS
                    .iter()
                    .find(|(color, _)| *color == brush.color)
                    .map_or("Пользовательский", |(_, name)| *name);
                row(&format!("Цвет: {color}"), Action::BrushColor, false);
                row(
                    &format!("Толщина: {} пикс.", brush.width),
                    Action::BrushWidth,
                    false,
                );
                row(
                    &format!("Непрозрачность: {}%", brush.opacity),
                    Action::BrushOpacity,
                    false,
                );
                row(
                    &format!("Исчезновение: {} с", brush.lifetime),
                    Action::BrushLifetime,
                    false,
                );
                row("Очистить мои рисунки", Action::ClearDrawing, false);
                row("Назад", back, false);
            }
        }
        if rows.is_empty() {
            return;
        }
        let gap = 6.0 * scale;
        let pad = 8.0 * scale;
        let heading_h = 29.0 * scale;
        let row_height = |action| {
            if action == Action::VolumeSlider {
                60.0 * scale
            } else {
                36.0 * scale
            }
        };
        let menu_width = 300.0 * scale;
        let menu_height = pad * 2.0
            + heading_h
            + rows
                .iter()
                .map(|(_, action, _)| row_height(*action))
                .sum::<f32>();
        let max_x = (self.width - menu_width - gap).max(gap);
        let max_y = (self.height - menu_height - gap).max(gap);
        let (menu_x, menu_y) = if x + button + gap + menu_width <= self.width {
            (x + button + gap, y.clamp(gap, max_y))
        } else if x >= menu_width + gap {
            (x - menu_width - gap, y.clamp(gap, max_y))
        } else {
            (x.clamp(gap, max_x), (y + button + gap).clamp(gap, max_y))
        };
        self.popup = Some(Rect {
            x: menu_x,
            y: menu_y,
            w: menu_width,
            h: menu_height,
        });
        let caption = match self.page {
            Page::Main => "Beam  /  Сеанс",
            Page::Screens | Page::Windows => "Экраны",
            Page::Settings | Page::Appearance => "Оверлей",
            Page::Disconnect => "Сеанс",
            Page::Stats => "Диагностика",
            Page::Previews => "BeamPiP",
            Page::Drawing => "Рисование",
            Page::WindowMode => "Режим окна",
            Page::Closed => "",
        };
        self.heading = Some((
            Rect {
                x: menu_x + pad * 2.0,
                y: menu_y + pad / 2.0,
                w: menu_width - pad * 4.0,
                h: heading_h,
            },
            caption.to_owned(),
        ));
        let mut offset = menu_y + pad + heading_h;
        for (label, action, accent) in rows {
            let h = row_height(action);
            let rect = Rect {
                x: menu_x + pad,
                y: offset,
                w: menu_width - pad * 2.0,
                h,
            };
            offset += h;
            if action == Action::VolumeSlider {
                self.slider = Some(rect);
            }
            self.cells.push(Cell {
                rect,
                label,
                action,
                accent,
            });
        }
    }

    pub fn render(
        &self,
        window: *mut c_void,
        notice: Option<(&str, Tone, Motion)>,
        ink: &[InkMark],
    ) {
        const SURFACE: u32 = 1 << 3;
        const ROW: u32 = 1 << 4;
        const TITLE: u32 = 1 << 5;
        const DANGER: u32 = 1 << 6;
        const SLIDER: u32 = 1 << 7;
        const TEXT_ONLY: u32 = 1 << 24;
        const CLASSIC_LOGO: u32 = 1 << 26;
        const TRAILING_ICON: u32 = 1 << 27;
        let mut draws: Vec<(Rect, Vec<u16>, u32)> = Vec::new();
        let mut draw = |rect, text: &str, style: u32| {
            let opacity = if style & CLASSIC_LOGO != 0 {
                u32::from(self.settings.opacity)
            } else {
                100
            } << 8;
            draws.push((
                rect,
                text.encode_utf16().chain([0]).collect(),
                style | opacity,
            ));
        };
        if let Some(rect) = self.popup {
            draw(rect, "", SURFACE);
        }
        if let Some((rect, label)) = &self.heading {
            draw(*rect, label, TITLE | TEXT_ONLY);
        }
        for (i, cell) in self.cells.iter().enumerate() {
            let hover = self.hover == Some(i);
            let mut style = u32::from(cell.accent) | (u32::from(hover) << 1);
            if cell.action == Action::Toggle {
                draw(cell.rect, "", style | 4 | CLASSIC_LOGO);
                continue;
            }
            if matches!(cell.action, Action::Close | Action::Open(Page::Disconnect)) {
                style |= DANGER;
            }
            if cell.action == Action::VolumeSlider {
                draw(
                    cell.rect,
                    &cell.label,
                    style | ROW | SLIDER | (u32::from(self.volume) << 16),
                );
            } else if let Some(symbol) = action_icon(cell.action, self.volume) {
                draw(cell.rect, "", style | ROW);
                let w = 30.0 * self.scale();
                draw(Rect { w, ..cell.rect }, symbol, style | TEXT_ONLY);
                let text_rect = Rect {
                    x: cell.rect.x + w,
                    w: cell.rect.w - w,
                    ..cell.rect
                };
                let opens = matches!(cell.action, Action::Open(page) if page != Page::Main);
                draw(
                    Rect {
                        w: if opens { text_rect.w - w } else { text_rect.w },
                        ..text_rect
                    },
                    &cell.label,
                    style | ROW | TEXT_ONLY,
                );
                if opens {
                    draw(
                        Rect {
                            x: cell.rect.x + cell.rect.w - w,
                            w,
                            ..cell.rect
                        },
                        "\u{e76c}",
                        TEXT_ONLY | TRAILING_ICON,
                    );
                }
            } else {
                draw(cell.rect, &cell.label, style | ROW);
            }
        }
        if self.enabled
            && let Some((notice, tone, motion)) = notice
            && motion.opacity != 0
        {
            let width = ((notice.chars().count() as f32 * 7.5) + 52.0)
                .clamp(152.0, 410.0)
                .min((self.width - 16.0).max(1.0));
            let x = (self.width - width) / 2.0;
            let y = 20.0 - f32::from(motion.up);
            let alpha = u32::from(motion.opacity) << 8;
            let tint = match tone {
                Tone::Blue => 0,
                Tone::Amber => 1 << 29,
                Tone::Green => 1 << 30,
            };
            draws.push((
                Rect {
                    x,
                    y,
                    w: width,
                    h: 34.0,
                },
                vec![0],
                (1 << 28) | tint | alpha,
            ));
            draws.push((
                Rect {
                    x: x + 26.0,
                    y,
                    w: (width - 36.0).max(1.0),
                    h: 34.0,
                },
                notice.encode_utf16().chain([0]).collect(),
                ROW | TEXT_ONLY | alpha,
            ));
        }
        let cells: Vec<_> = draws
            .iter()
            .map(|(rect, text, style)| NativeCell {
                rect: *rect,
                text: text.as_ptr(),
                style: *style | (u32::from(self.work_palette) << 31),
            })
            .collect();
        const LOGO: &[u8] = include_bytes!(
            "../../../../server/src_assets/common/assets/web/public/images/logo-beam-45.png"
        );
        unsafe {
            beam_window_overlay(
                window,
                cells.as_ptr(),
                cells.len(),
                ink.as_ptr(),
                ink.len(),
                LOGO.as_ptr(),
                LOGO.len(),
            )
        };
    }
}

fn action_icon(action: Action, volume: u8) -> Option<&'static str> {
    Some(match action {
        Action::Cursor => "\u{e962}",
        Action::DrawingToggle => "\u{e70f}",
        Action::Fullscreen | Action::Open(Page::WindowMode) => "\u{e740}",
        Action::Stretch => "\u{e740}",
        Action::Open(Page::Screens | Page::Windows) | Action::Screen(_, _) => "\u{e7f4}",
        Action::Open(Page::Previews) | Action::Preview(_) | Action::ClosePreview => "\u{e73f}",
        Action::Mute if volume == 0 => "\u{e74f}",
        Action::Mute => "\u{e767}",
        Action::Control => "\u{e765}",
        Action::Open(Page::Stats) => "\u{e9d9}",
        Action::Open(Page::Settings | Page::Appearance) => "\u{e713}",
        Action::Open(Page::Drawing) => "\u{e76d}",
        Action::Open(Page::Disconnect) | Action::Close => "\u{e778}",
        Action::Open(Page::Main | Page::Closed) => "\u{e72b}",
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn test_overlay() -> Overlay {
        Overlay::new(
            OverlaySettings::default(),
            1280,
            720,
            vec![1, 2],
            true,
            true,
            0,
            true,
            false,
            true,
            true,
            "Рабочий".to_owned(),
        )
    }

    #[test]
    fn overlay_uses_dips_and_the_toast_area_never_captures_mouse_input() {
        let mut overlay = test_overlay();
        assert!(overlay.set_surface([800.0, 600.0]));
        let event = |x, y| Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            x,
            y,
            width: 1600,
            height: 1200,
            ..Event::default()
        };
        // Top center is reserved for render-only notices at both 100% and 200%.
        assert!(overlay.handle(&event(800.0, 50.0)).is_none());
        assert!(overlay.handle(&event(48.0, 48.0)).is_some());
    }

    #[test]
    fn restoring_input_and_sound_are_available_on_main_menu() {
        let mut overlay = test_overlay();
        overlay.toggle();
        assert!(
            overlay
                .cells
                .iter()
                .any(|cell| cell.action == Action::Control && cell.label == "Включить управление")
        );
        overlay.invoke(Action::Mute);
        assert!(overlay.action.take() == Some(Action::Volume(100)));
        overlay.set_volume(35);
        overlay.invoke(Action::Mute);
        assert!(overlay.action.take() == Some(Action::Volume(0)));
        overlay.set_volume(0);
        overlay.invoke(Action::Mute);
        assert!(overlay.action.take() == Some(Action::Volume(35)));
    }

    #[test]
    fn classic_volume_drag_stays_local_and_clamps() {
        let mut overlay = test_overlay();
        overlay.toggle();
        assert!(overlay.page == Page::Main);
        let slider = overlay.slider.unwrap();
        let y = slider.y + slider.h * 0.75;
        assert_eq!(
            overlay.handle(&Event {
                kind: BUTTON,
                code: 1,
                flags: DOWN,
                x: slider.x + slider.w / 2.0,
                y,
                ..Event::default()
            }),
            Some(REDRAW)
        );
        assert!(overlay.action.take() == Some(Action::Volume(50)));
        overlay.set_volume(50);
        assert_eq!(
            overlay.handle(&Event {
                kind: MOTION,
                x: slider.x - 100.0,
                y,
                ..Event::default()
            }),
            Some(REDRAW)
        );
        assert!(overlay.action.take() == Some(Action::Volume(0)));
        assert_eq!(
            overlay.handle(&Event {
                kind: BUTTON,
                code: 1,
                x: slider.x - 100.0,
                y,
                ..Event::default()
            }),
            Some(REDRAW)
        );
        assert!(overlay.press.is_none());
    }

    #[test]
    fn classic_menu_uses_available_side_of_the_launcher() {
        let mut overlay = test_overlay();
        overlay.toggle();
        let tile = overlay.cells[0].rect;
        let popup = overlay.popup.unwrap();
        assert!(popup.x > tile.x + tile.w);
        overlay.settings.x = 1.0;
        overlay.layout();
        let tile = overlay.cells[0].rect;
        let popup = overlay.popup.unwrap();
        assert!(popup.x + popup.w < tile.x);
    }
}

fn next(current: u8, values: &[u8]) -> u8 {
    values
        .iter()
        .copied()
        .find(|&v| v > current)
        .unwrap_or(values[0])
}
