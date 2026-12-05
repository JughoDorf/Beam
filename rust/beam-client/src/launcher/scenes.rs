use std::{cell::RefCell, ptr, sync::Arc};

use beam_protocol::applist::App;
use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::InvalidateRect,
    System::LibraryLoader::GetModuleHandleW,
    UI::{
        Controls::{DRAWITEMSTRUCT, SetScrollInfo, ShowScrollBar},
        Input::KeyboardAndMouse::{
            GetFocus, SetFocus, VK_DOWN, VK_LEFT, VK_RETURN, VK_RIGHT, VK_UP,
        },
        Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass},
        WindowsAndMessaging::*,
    },
};

use super::{DISPLAY_AREA, DISPLAY_BACK, DISPLAY_TITLE, LOADING_VIEW, STATUS, layout, theme, wide};

pub const SCREEN_FIRST: i32 = 2000;
const SUBCLASS: usize = 1;
const CELL_WIDTH: i32 = 300;
const CELL_HEIGHT: i32 = 262;

#[derive(Clone, Copy, Default, PartialEq, Eq)]
pub enum Page {
    #[default]
    Hosts,
    Screens,
    Loading,
}

#[derive(Clone, Copy)]
pub struct RequestedMode {
    pub width: i32,
    pub height: i32,
    pub fps: i32,
}

#[derive(Clone, Copy)]
pub struct Monitor {
    pub index: usize,
    pub number: Option<u32>,
    pub x: i64,
    pub y: i64,
    pub width: i64,
    pub height: i64,
}

#[derive(Default)]
struct Picker {
    apps: Arc<[App]>,
    desktop: Vec<Monitor>,
    buttons: Vec<HWND>,
    request: Option<RequestedMode>,
    top: i32,
}

thread_local! {
    static PICKER: RefCell<Picker> = RefCell::new(Picker::default());
}

pub fn screen_title(app: &App) -> String {
    match (app.virtual_display, app.number) {
        (1, _) => "Виртуальный экран".to_owned(),
        (_, Some(number)) if number > 0 => format!("Экран {number}"),
        _ => app.display_title().to_owned(),
    }
}

pub(super) fn monitor_layout(apps: &[App]) -> Vec<Monitor> {
    let mut monitors = apps
        .iter()
        .enumerate()
        .filter(|(_, app)| app.is_physical_display() && app.width > 0 && app.height > 0)
        .map(|(index, app)| Monitor {
            index,
            number: app.number,
            x: i64::from(app.x),
            y: i64::from(app.y),
            width: i64::from(app.width),
            height: i64::from(app.height),
        })
        .collect::<Vec<_>>();
    if monitors
        .iter()
        .all(|monitor| monitor.x == 0 && monitor.y == 0)
    {
        let mut x = 0;
        for monitor in &mut monitors {
            monitor.x = x;
            x += monitor.width;
        }
    }
    monitors
}

pub fn install(owner: HWND) {
    let panel = unsafe { GetDlgItem(owner, DISPLAY_AREA) };
    unsafe {
        SetWindowLongW(panel, GWL_EXSTYLE, WS_EX_CONTROLPARENT as i32);
        SetWindowSubclass(panel, Some(panel_proc), SUBCLASS, 0);
    }
}

pub fn set_apps(owner: HWND, apps: Arc<[App]>, request: RequestedMode) {
    let panel = unsafe { GetDlgItem(owner, DISPLAY_AREA) };
    let previous = PICKER.with_borrow_mut(|state| {
        state.desktop = monitor_layout(&apps);
        state.apps = apps.clone();
        state.request = Some(request);
        state.top = 0;
        std::mem::take(&mut state.buttons)
    });
    for button in previous {
        unsafe { DestroyWindow(button) };
    }
    let font = unsafe { SendMessageW(owner, WM_GETFONT, 0, 0) };
    let class = wide("BUTTON");
    let mut buttons = Vec::with_capacity(apps.len());
    for (index, app) in apps.iter().enumerate() {
        let id = (SCREEN_FIRST as usize + index) as HMENU;
        let button = unsafe {
            CreateWindowExW(
                0,
                class.as_ptr(),
                wide(&screen_title(app)).as_ptr(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW as u32,
                0,
                0,
                1,
                1,
                panel,
                id,
                GetModuleHandleW(ptr::null()),
                ptr::null(),
            )
        };
        if !button.is_null() {
            unsafe {
                SendMessageW(button, WM_SETFONT, font as usize, 0);
                SetWindowSubclass(button, Some(button_proc), SUBCLASS, 0);
            }
        }
        buttons.push(button);
    }
    PICKER.with_borrow_mut(|state| state.buttons = buttons);
    place_cards(panel, None, false);
}

pub fn set_request(owner: HWND, request: RequestedMode) {
    PICKER.with_borrow_mut(|state| state.request = Some(request));
    let panel = unsafe { GetDlgItem(owner, DISPLAY_AREA) };
    let controls = PICKER.with_borrow(|state| state.buttons.clone());
    for button in controls {
        unsafe { InvalidateRect(button, ptr::null(), 0) };
    }
    unsafe { InvalidateRect(panel, ptr::null(), 0) };
}

pub fn focus_first(owner: HWND) {
    let first = PICKER.with_borrow(|state| {
        state
            .buttons
            .iter()
            .copied()
            .find(|button| !button.is_null())
    });
    unsafe { SetFocus(first.unwrap_or_else(|| GetDlgItem(owner, DISPLAY_BACK))) };
}

pub fn arrange(owner: HWND) {
    let mut area = RECT::default();
    if unsafe { GetClientRect(owner, &mut area) } == 0 {
        return;
    }
    let dpi = layout::dpi(owner);
    let px = |value| layout::scale(value, dpi);
    let nav = px(if theme::swiss() { 64 } else { 58 });
    let header = layout::header_height(owner, area.right);
    let status = unsafe { IsWindowVisible(GetDlgItem(owner, STATUS)) != 0 };
    let bottom = area.bottom - if status { px(35) } else { 0 };
    unsafe {
        for (id, x, y, w, h) in [
            (DISPLAY_BACK, px(12), (nav - px(38)) / 2, px(38), px(38)),
            (DISPLAY_TITLE, px(75), 0, (area.right - px(150)).max(1), nav),
            (
                DISPLAY_AREA,
                0,
                header,
                area.right,
                (bottom - header).max(1),
            ),
            (LOADING_VIEW, 0, 0, area.right, area.bottom),
        ] {
            MoveWindow(GetDlgItem(owner, id), x, y, w, h, 0);
        }
        if status && IsWindowVisible(GetDlgItem(owner, DISPLAY_AREA)) != 0 {
            MoveWindow(
                GetDlgItem(owner, STATUS),
                px(16),
                bottom,
                area.right - px(32),
                px(30),
                0,
            );
        }
    }
    let panel = unsafe { GetDlgItem(owner, DISPLAY_AREA) };
    if unsafe { GetWindowLongW(panel, GWL_STYLE) as u32 & WS_VISIBLE != 0 } {
        place_cards(panel, None, false);
    }
}

fn columns(width: i32, dpi: i32) -> usize {
    (width / layout::scale(CELL_WIDTH, dpi)).max(1) as usize
}

fn place_cards(panel: HWND, scroll: Option<i32>, ensure_focus: bool) {
    let mut area = RECT::default();
    let mut frame = RECT::default();
    if unsafe { GetClientRect(panel, &mut area) == 0 || GetWindowRect(panel, &mut frame) == 0 } {
        return;
    }
    let dpi = layout::dpi(panel);
    let px = |value| layout::scale(value, dpi);
    let (buttons, mut top) = PICKER.with_borrow(|state| (state.buttons.clone(), state.top));
    let cols = columns(frame.right - frame.left, dpi).min(buttons.len().max(1));
    let content_height = px(24) + buttons.len().div_ceil(cols) as i32 * px(CELL_HEIGHT) + px(8);
    let max = (content_height - area.bottom).max(0);
    let scrolling = unsafe { GetWindowLongW(panel, GWL_STYLE) as u32 & WS_VSCROLL != 0 };
    if scrolling != (max > 0) {
        unsafe {
            ShowScrollBar(panel, SB_VERT, i32::from(max > 0));
            GetClientRect(panel, &mut area);
        }
    }
    top = scroll.unwrap_or(top);
    if ensure_focus {
        let focused = unsafe { GetFocus() };
        if let Some(index) = buttons.iter().position(|&button| button == focused) {
            let first = px(24) + (index / cols) as i32 * px(CELL_HEIGHT);
            if first < top {
                top = first;
            } else if first + px(246) > top + area.bottom {
                top = first + px(246) - area.bottom;
            }
        }
    }
    top = top.clamp(0, max);
    PICKER.with_borrow_mut(|state| state.top = top);
    if max > 0 {
        let info = SCROLLINFO {
            cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
            fMask: SIF_PAGE | SIF_POS | SIF_RANGE,
            nMin: 0,
            nMax: content_height.saturating_sub(1),
            nPage: area.bottom.max(1) as u32,
            nPos: top,
            ..Default::default()
        };
        unsafe { SetScrollInfo(panel, SB_VERT, &info, 1) };
    }
    let stride_x = px(CELL_WIDTH).min((area.right / cols as i32).max(1));
    let leading = (area.right - (cols as i32) * stride_x) / 2;
    let width = px(284).min((stride_x - px(10)).max(1));
    for (index, button) in buttons.into_iter().enumerate() {
        if button.is_null() {
            continue;
        }
        let x = leading + (index % cols) as i32 * stride_x + (stride_x - width) / 2;
        let y = px(24) + (index / cols) as i32 * px(CELL_HEIGHT) - top;
        unsafe { MoveWindow(button, x, y, width, px(246), 1) };
    }
    unsafe { InvalidateRect(panel, ptr::null(), 1) };
}

unsafe extern "system" fn panel_proc(
    panel: HWND,
    message: u32,
    wparam: usize,
    lparam: isize,
    id: usize,
    _: usize,
) -> isize {
    match message {
        WM_DRAWITEM => {
            if let Some(item) = unsafe { (lparam as *const DRAWITEMSTRUCT).as_ref() }
                && let Some(index) = item.CtlID.checked_sub(SCREEN_FIRST as u32)
            {
                PICKER.with_borrow(|state| {
                    if let Some(app) = state.apps.get(index as usize) {
                        theme::paint_screen(
                            item,
                            index as usize,
                            app,
                            &state.desktop,
                            state.request,
                        );
                    }
                });
                return 1;
            }
        }
        WM_ERASEBKGND | WM_PRINTCLIENT => {
            theme::paint_scene_background(panel, wparam as _);
            return 1;
        }
        WM_COMMAND => {
            let screen = wparam as u16 as i32;
            if screen >= SCREEN_FIRST && wparam >> 16 == 0 {
                unsafe { PostMessageW(GetParent(panel), WM_COMMAND, wparam, lparam) };
                return 0;
            }
        }
        WM_MOUSEWHEEL => {
            let delta = (wparam >> 16) as i16 as i32;
            let current = PICKER.with_borrow(|state| state.top);
            let step = layout::scale(72, layout::dpi(panel));
            place_cards(panel, Some(current - (delta * step) / 120), false);
            return 0;
        }
        WM_VSCROLL => {
            let mut info = SCROLLINFO {
                cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
                fMask: SIF_ALL,
                ..Default::default()
            };
            if unsafe { GetScrollInfo(panel, SB_VERT, &mut info) } != 0 {
                let position = match wparam as u16 as i32 {
                    SB_LINEUP => info.nPos - 30,
                    SB_LINEDOWN => info.nPos + 30,
                    SB_PAGEUP => info.nPos - info.nPage as i32,
                    SB_PAGEDOWN => info.nPos + info.nPage as i32,
                    SB_TOP => 0,
                    SB_BOTTOM => info.nMax,
                    SB_THUMBTRACK | SB_THUMBPOSITION => info.nTrackPos,
                    _ => return 0,
                };
                place_cards(panel, Some(position), false);
            }
            return 0;
        }
        WM_NCDESTROY => {
            PICKER.with_borrow_mut(|state| *state = Picker::default());
            unsafe { RemoveWindowSubclass(panel, Some(panel_proc), id) };
        }
        _ => {}
    }
    unsafe { DefSubclassProc(panel, message, wparam, lparam) }
}

unsafe extern "system" fn button_proc(
    button: HWND,
    message: u32,
    wparam: usize,
    lparam: isize,
    id: usize,
    _: usize,
) -> isize {
    let panel = unsafe { GetParent(button) };
    match message {
        WM_GETDLGCODE
            if matches!(
                wparam as u16,
                VK_RETURN | VK_LEFT | VK_RIGHT | VK_UP | VK_DOWN
            ) =>
        {
            return (DLGC_WANTARROWS | DLGC_WANTMESSAGE) as isize;
        }
        WM_MOUSEWHEEL => return unsafe { SendMessageW(panel, message, wparam, lparam) },
        WM_SETFOCUS => place_cards(panel, None, true),
        WM_KEYDOWN => {
            let key = wparam as u16;
            let index = (unsafe { GetDlgCtrlID(button) } - SCREEN_FIRST) as usize;
            if key == VK_RETURN {
                unsafe {
                    PostMessageW(
                        GetParent(panel),
                        WM_COMMAND,
                        SCREEN_FIRST as usize + index,
                        0,
                    )
                };
                return 0;
            }
            if matches!(key, VK_LEFT | VK_RIGHT | VK_UP | VK_DOWN) {
                let mut frame = RECT::default();
                unsafe { GetWindowRect(panel, &mut frame) };
                let columns = columns(frame.right - frame.left, layout::dpi(panel));
                let next = match key {
                    VK_LEFT => index.saturating_sub(1),
                    VK_UP => index.saturating_sub(columns),
                    VK_DOWN => index + columns,
                    _ => index + 1,
                };
                let target = PICKER.with_borrow(|state| state.buttons.get(next).copied());
                if let Some(target) = target.filter(|button| !button.is_null()) {
                    unsafe { SetFocus(target) };
                }
                return 0;
            }
        }
        WM_NCDESTROY => unsafe {
            RemoveWindowSubclass(button, Some(button_proc), id);
        },
        _ => {}
    }
    unsafe { DefSubclassProc(button, message, wparam, lparam) }
}
