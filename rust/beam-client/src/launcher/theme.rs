use std::{
    cell::{Cell, RefCell},
    collections::HashMap,
    ptr,
    sync::{
        OnceLock,
        atomic::{AtomicBool, Ordering},
    },
};

use serde::{Deserialize, Serialize};
use windows_registry::CURRENT_USER;
use windows_sys::Win32::{
    Foundation::{HANDLE, HWND, LPARAM, POINT, RECT, SIZE, WPARAM},
    Graphics::{
        Dwm::{DWMWA_USE_IMMERSIVE_DARK_MODE, DwmSetWindowAttribute},
        Gdi::*,
    },
    UI::{
        Controls::*,
        Input::KeyboardAndMouse::{GetFocus, IsWindowEnabled},
        Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass},
        WindowsAndMessaging::*,
    },
};

use super::{
    ACCOUNT_SIGN_OUT, ADAPTIVE_NETWORK, ADD, ADDRESS, APP_TAB, AUDIO, AUDIO_LAYOUT, AUTO_DISCOVERY,
    BEAM_BUTTON_VISIBLE, BITRATE, CODEC, COLOR_MODE, COMPUTERS_LABEL, DECODER, DISPLAY_BACK,
    DISPLAY_TITLE, DRAW_COLOR, DRAW_ERASER, FOOTER, FPS_LABEL, FRAMERATE, FULL_MODE, FULLSCREEN,
    GRID_TOGGLE, HOST, HOST_RIGHT, INPUT_TAB, LIST_TOGGLE, LOADING_VIEW, MODE, NETWORK_TAB,
    OFFLINE_TOGGLE, OVERLAY_OPACITY, OVERLAY_SCALE, OVERLAY_TAB, PASSWORD, PIP, PREFERENCE_BACK,
    PREFERENCE_DESCRIPTION, PREFERENCE_PROFILE, PREFERENCE_SECTION, PREFERENCE_TITLE,
    PREFERENCE_VERSION, QUALITY, QUALITY_BITRATE, QUALITY_MORE, REFRESH, RESOLUTION,
    RESOLUTION_LABEL, SEARCH, SEARCH_DISCOVER, SEARCH_LABEL, SESSION_TAB, SETTINGS, SOUND_TAB,
    STATUS, STRETCH, THEME_STYLE, TITLE, UPDATE_AUTOCHECK, UPDATE_AUTOINSTALL,
    UPDATES, USER, VIDEO_TAB, VIEW_ONLY, WORK_MODE, cards,
    icons::{self, Icon},
    layout, menus, monitor, preferences_page_active, scenes, settings_view, wide,
};

#[derive(Clone, Copy, Default, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Style {
    #[default]
    Beam,
    Swiss,
}

#[derive(Clone, Copy, Default, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum ColorMode {
    #[default]
    System,
    Light,
    Dark,
}

#[derive(Clone, Copy, Default, Deserialize, Eq, PartialEq, Serialize)]
#[serde(default)]
pub struct Appearance {
    pub style: Style,
    pub color_mode: ColorMode,
}

struct Palette {
    background: u32,
    toolbar: u32,
    toolbar_border: u32,
    surface: u32,
    border: u32,
    selected: u32,
    hover: u32,
    feature: u32,
    feature_text: u32,
    selection_line: u32,
    primary: u32,
    primary_pressed: u32,
    primary_text: u32,
    focus: u32,
    text: u32,
    muted: u32,
    offline: u32,
    monitor: u32,
    online: u32,
    warning: u32,
}

// Color values from the four palettes in client/app/gui/BeamPalettes.js.
const PALETTES: [Palette; 4] = [
    Palette {
        background: 0xf2f5fa,
        toolbar: 0xffffff,
        toolbar_border: 0xe1e7f0,
        surface: 0xffffff,
        border: 0xd6dfeb,
        selected: 0xe8f0ff,
        hover: 0xf0f4fb,
        feature: 0xe8f0ff,
        feature_text: 0x2458b5,
        selection_line: 0x3776e5,
        primary: 0x2864d8,
        primary_pressed: 0x1c53be,
        primary_text: 0xffffff,
        focus: 0x3776e5,
        text: 0x19263c,
        muted: 0x5e6c81,
        offline: 0x8d9bac,
        monitor: 0xebf0f7,
        online: 0x248254,
        warning: 0xa96a23,
    },
    Palette {
        background: 0x111823,
        toolbar: 0x172130,
        toolbar_border: 0x29374a,
        surface: 0x1c2839,
        border: 0x314259,
        selected: 0x243449,
        hover: 0x243449,
        feature: 0x213b61,
        feature_text: 0xadcfff,
        selection_line: 0x3873dd,
        primary: 0x3873dd,
        primary_pressed: 0x2252b3,
        primary_text: 0xffffff,
        focus: 0x76a8ff,
        text: 0xe9eff8,
        muted: 0xa4b3c8,
        offline: 0x8190a4,
        monitor: 0x142031,
        online: 0x68c997,
        warning: 0xe5b36c,
    },
    Palette {
        background: 0xf5f3ee,
        toolbar: 0xfaf9f5,
        toolbar_border: 0xdad7ce,
        surface: 0xfdfcf9,
        border: 0xd4d2c7,
        selected: 0xe5ebe0,
        hover: 0xf0eee6,
        feature: 0xe5ebe0,
        feature_text: 0x354d3c,
        selection_line: 0xc18e5c,
        primary: 0x29372f,
        primary_pressed: 0x405247,
        primary_text: 0xffffff,
        focus: 0xa56b30,
        text: 0x252e28,
        muted: 0x636f64,
        offline: 0x8e968c,
        monitor: 0xe9ece3,
        online: 0x397d54,
        warning: 0xa56b30,
    },
    Palette {
        background: 0x151c19,
        toolbar: 0x19221d,
        toolbar_border: 0x344339,
        surface: 0x202c24,
        border: 0x374b3e,
        selected: 0x304536,
        hover: 0x29392e,
        feature: 0x304536,
        feature_text: 0xc5ddc5,
        selection_line: 0xcea273,
        primary: 0xdce7d8,
        primary_pressed: 0xf1f6ed,
        primary_text: 0x1c2c20,
        focus: 0xcea273,
        text: 0xe8efe5,
        muted: 0xabbbaa,
        offline: 0x899e8e,
        monitor: 0x17271d,
        online: 0x84c49b,
        warning: 0xdfb882,
    },
];

thread_local! {
    static APPEARANCE: Cell<Appearance> = Cell::new(Appearance::default());
    static UI_FONTS: RefCell<HashMap<(i32, i32), HFONT>> = RefCell::new(HashMap::new());
    static ACTIVE: Cell<usize> = const { Cell::new(0) };
}

// GDI COLORREF stores the red byte first.
const fn colorref(rgb: u32) -> u32 {
    rgb.swap_bytes() >> 8
}

fn palette() -> &'static Palette {
    &PALETTES[ACTIVE.get()]
}

pub fn swiss() -> bool {
    APPEARANCE.get().style == Style::Swiss
}

fn corner(radius: i32) -> i32 {
    if APPEARANCE.get().style == Style::Swiss {
        3
    } else {
        radius
    }
}

pub fn select(appearance: Appearance) {
    let dark = match appearance.color_mode {
        ColorMode::System => system_dark(),
        ColorMode::Light => false,
        ColorMode::Dark => true,
    };
    APPEARANCE.set(appearance);
    ACTIVE.set(2 * usize::from(appearance.style == Style::Swiss) + usize::from(dark));
}

pub(super) fn system_dark() -> bool {
    CURRENT_USER
        .open(r"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize")
        .and_then(|key| key.get_u32("AppsUseLightTheme"))
        .is_ok_and(|light| light == 0)
}

static ONEST_LOADED: AtomicBool = AtomicBool::new(false);

pub struct Font(HANDLE);

impl Font {
    pub fn load() -> Self {
        const FONT: &[u8] = include_bytes!("../../../../client/app/res/fonts/Onest-Variable.ttf");
        let mut loaded = 0;
        let font = unsafe {
            AddFontMemResourceEx(
                FONT.as_ptr().cast(),
                FONT.len() as u32,
                ptr::null(),
                &mut loaded,
            )
        };
        ONEST_LOADED.store(!font.is_null() && loaded != 0, Ordering::Relaxed);
        Self(font)
    }

    pub fn family() -> &'static str {
        if ONEST_LOADED.load(Ordering::Relaxed) {
            "Onest"
        } else {
            "Segoe UI"
        }
    }
}

impl Drop for Font {
    fn drop(&mut self) {
        UI_FONTS.with_borrow_mut(|fonts| {
            for (_, font) in fonts.drain() {
                if !font.is_null() {
                    unsafe { DeleteObject(font) };
                }
            }
        });
        if !self.0.is_null() {
            unsafe { RemoveFontMemResourceEx(self.0) };
            ONEST_LOADED.store(false, Ordering::Relaxed);
        }
    }
}

fn icon() -> HICON {
    static ICON: OnceLock<usize> = OnceLock::new();
    *ICON.get_or_init(|| {
        const FILE: &[u8] = include_bytes!("../../../../server/beam.ico");
        let count = u16::from_le_bytes([FILE[4], FILE[5]]) as usize;
        FILE[6..]
            .chunks_exact(16)
            .take(count)
            .find(|entry| entry[0] == 48 && entry[1] == 48)
            .and_then(|entry| {
                let length = u32::from_le_bytes(entry[8..12].try_into().ok()?) as usize;
                let start = u32::from_le_bytes(entry[12..16].try_into().ok()?) as usize;
                let data = FILE.get(start..start.checked_add(length)?)?;
                Some(unsafe {
                    CreateIconFromResourceEx(
                        data.as_ptr(),
                        length as u32,
                        1,
                        0x0003_0000,
                        48,
                        48,
                        0,
                    ) as usize
                })
            })
            .unwrap_or_default()
    }) as HICON
}

fn set_titlebar(window: HWND) {
    let dark = i32::from(system_dark());
    unsafe {
        DwmSetWindowAttribute(
            window,
            DWMWA_USE_IMMERSIVE_DARK_MODE as u32,
            (&dark as *const i32).cast(),
            size_of::<i32>() as u32,
        );
    }
}

pub fn refresh(window: HWND) {
    set_titlebar(window);
    unsafe {
        RedrawWindow(
            window,
            ptr::null(),
            ptr::null_mut(),
            RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME,
        );
    }
}

pub fn init(window: HWND) {
    set_titlebar(window);
    unsafe {
        let icon = icon();
        if !icon.is_null() {
            SendMessageW(window, WM_SETICON, ICON_SMALL as usize, icon as isize);
            SendMessageW(window, WM_SETICON, ICON_BIG as usize, icon as isize);
        }
        SendMessageW(window, DM_SETDEFID, IDOK as usize, 0);
    }
}

pub fn install_search(window: HWND) {
    unsafe { SetWindowSubclass(GetDlgItem(window, SEARCH), Some(search_proc), 1, 0) };
}

unsafe extern "system" fn search_proc(
    control: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    id: usize,
    _: usize,
) -> isize {
    if message == WM_NCDESTROY {
        unsafe { RemoveWindowSubclass(control, Some(search_proc), id) };
    }
    let result = unsafe { DefSubclassProc(control, message, wparam, lparam) };
    let window = unsafe { GetParent(control) };
    if matches!(message, WM_SETFOCUS | WM_KILLFOCUS) {
        unsafe { InvalidateRect(window, ptr::null(), 0) };
    }
    if !matches!(message, WM_PAINT | WM_PRINTCLIENT)
        || unsafe { GetWindowTextLengthW(control) } != 0
    {
        return result;
    }
    let dc = if message == WM_PAINT {
        unsafe { GetDC(control) }
    } else {
        wparam as HDC
    };
    if dc.is_null() {
        return result;
    }
    let mut area = RECT::default();
    unsafe {
        GetClientRect(control, &mut area);
        SetBkMode(dc, TRANSPARENT as i32);
    }
    let dpi = layout::dpi(window);
    let hint = if layout::logical_width(window) < 760 {
        "Поиск или ID…"
    } else {
        "Поиск сервера или ID…"
    };
    with_ui_font(dc, dpi, 13, 400, || {
        paint_text(dc, area, hint, palette().muted, DT_LEFT);
    });
    if message == WM_PAINT {
        unsafe { ReleaseDC(control, dc) };
    }
    result
}

pub fn set_active(window: HWND, id: i32, active: bool) {
    unsafe {
        let control = GetDlgItem(window, id);
        if SetWindowLongPtrW(control, GWLP_USERDATA, isize::from(active)) != isize::from(active) {
            InvalidateRect(control, ptr::null(), 0);
        }
    }
}

pub fn handle(window: HWND, message: u32, wparam: WPARAM, lparam: LPARAM) -> Option<isize> {
    let palette = palette();
    match message {
        WM_SETTINGCHANGE if APPEARANCE.get().color_mode == ColorMode::System => {
            select(APPEARANCE.get());
            refresh(window);
            None
        }
        WM_SETTINGCHANGE => {
            set_titlebar(window);
            None
        }
        WM_CTLCOLORDLG | WM_CTLCOLORSTATIC | WM_CTLCOLORBTN | WM_CTLCOLOREDIT
        | WM_CTLCOLORLISTBOX => {
            static BRUSHES: [OnceLock<usize>; 8] = [const { OnceLock::new() }; 8];
            let control = lparam as HWND;
            let id = unsafe { GetDlgCtrlID(control) };
            let field = (message == WM_CTLCOLOREDIT && id != SEARCH)
                || (message == WM_CTLCOLORLISTBOX && !matches!(id, HOST | HOST_RIGHT))
                || (!unsafe { GetDlgItem(window, PREFERENCE_BACK) }.is_null()
                    && settings_view::is_group_control(id));
            let background = if field {
                palette.surface
            } else {
                palette.background
            };
            static POPUP_BRUSHES: [OnceLock<usize>; 4] = [const { OnceLock::new() }; 4];
            let (brush, background) =
                if !field && !unsafe { GetDlgItem(window, QUALITY_BITRATE) }.is_null() {
                    (&POPUP_BRUSHES[ACTIVE.get()], palette.toolbar)
                } else {
                    (&BRUSHES[ACTIVE.get() * 2 + usize::from(field)], background)
                };
            let hdc = wparam as HDC;
            let text = if matches!(id, STATUS | PREFERENCE_DESCRIPTION) {
                palette.muted
            } else {
                palette.text
            };
            unsafe {
                SetTextColor(hdc, colorref(text));
                SetBkColor(hdc, colorref(background));
            }
            Some(
                *brush.get_or_init(|| unsafe { CreateSolidBrush(colorref(background)) as usize })
                    as isize,
            )
        }
        WM_MEASUREITEM => {
            let item = unsafe { (lparam as *mut MEASUREITEMSTRUCT).as_mut() }?;
            if item.CtlType == ODT_MENU {
                return menus::measure(window, item);
            }
            item.itemHeight = row_height(window, item.CtlID as i32)? as u32;
            Some(1)
        }
        WM_DRAWITEM => {
            let item = unsafe { (lparam as *const DRAWITEMSTRUCT).as_ref() }?;
            if item.CtlType == ODT_MENU {
                return menus::paint(item);
            }
            if !matches!(item.CtlID as i32, HOST | HOST_RIGHT) {
                paint_item(item);
            }
            Some(1)
        }
        WM_COMMAND if matches!((wparam >> 16) as u32, CBN_SELCHANGE | CBN_CLOSEUP) => {
            let control = lparam as HWND;
            if !control.is_null() {
                unsafe { InvalidateRect(control, ptr::null(), 0) };
            }
            None
        }
        WM_PAINT if !unsafe { GetDlgItem(window, SEARCH) }.is_null() => {
            paint_fields(window, &[SEARCH], true);
            Some(1)
        }
        WM_PAINT if !unsafe { GetDlgItem(window, QUALITY_BITRATE) }.is_null() => {
            paint_quality_popup(window);
            Some(1)
        }
        WM_PAINT if !unsafe { GetDlgItem(window, ADDRESS) }.is_null() => {
            paint_fields(window, &[ADDRESS, USER, PASSWORD], false);
            Some(1)
        }
        WM_PAINT if !unsafe { GetDlgItem(window, BITRATE) }.is_null() => {
            paint_fields(
                window,
                &[
                    BITRATE,
                    OVERLAY_SCALE,
                    OVERLAY_OPACITY,
                    super::DRAW_WIDTH,
                    super::DRAW_LIFETIME,
                    super::DRAW_OPACITY,
                ],
                false,
            );
            Some(1)
        }
        _ => None,
    }
}

pub fn menu_brush() -> HBRUSH {
    unsafe { CreateSolidBrush(colorref(palette().toolbar)) }
}

pub fn measure_menu(window: HWND, item: &mut MEASUREITEMSTRUCT, row: &menus::Row) {
    use menus::Role;
    let dpi = row.dpi.get();
    let px = |value| layout::scale(value, dpi);
    item.itemHeight = px(match row.role {
        Role::Action => 33,
        Role::Heading => 36,
        Role::Separator => 8,
    }) as u32;
    let dc = unsafe { GetDC(window) };
    let mut width = px(188);
    if !dc.is_null() {
        with_ui_font(dc, dpi, 13, 400, || {
            width = (text_width(dc, &row.label) + px(42)).clamp(px(188), px(294));
        });
        unsafe { ReleaseDC(window, dc) };
    }
    item.itemWidth = width as u32;
}

pub fn paint_menu(item: &DRAWITEMSTRUCT, row: &menus::Row) {
    use menus::Role;
    let palette = palette();
    let dc = item.hDC;
    let area = item.rcItem;
    let dpi = row.dpi.get();
    let px = |value| layout::scale(value, dpi);
    solid_rect(dc, &area, palette.toolbar);
    let mut content = RECT {
        left: area.left + px(4),
        right: area.right - px(4),
        ..area
    };
    if row.role == Role::Separator {
        let line = (area.top + area.bottom) / 2;
        solid_rect(
            dc,
            &RECT {
                top: line,
                bottom: line + 1,
                ..content
            },
            palette.border,
        );
        return;
    }
    if row.role == Role::Action && item.itemState & ODS_SELECTED != 0 {
        content.top += 1;
        content.bottom -= 1;
        box_fill(
            dc,
            content,
            palette.hover,
            palette.hover,
            ui_radius(dpi, false),
        );
    }
    content.left += px(10);
    content.right -= px(8);
    let ink = if row.role == Role::Heading {
        palette.muted
    } else if row.checked {
        palette.feature_text
    } else {
        palette.text
    };
    let label = if row.checked {
        format!("✓   {}", row.label)
    } else {
        row.label.clone()
    };
    unsafe { SetBkMode(dc, TRANSPARENT as i32) };
    with_ui_font(
        dc,
        dpi,
        13,
        if row.role == Role::Heading || row.checked {
            600
        } else {
            400
        },
        || paint_text(dc, content, &label, ink, DT_LEFT),
    );
}

fn paint_quality_popup(window: HWND) {
    let palette = palette();
    unsafe {
        let mut paint = PAINTSTRUCT::default();
        let dc = BeginPaint(window, &mut paint);
        let mut rect = RECT::default();
        GetClientRect(window, &mut rect);
        box_fill(
            dc,
            rect,
            palette.toolbar,
            palette.border,
            ui_radius(layout::dpi(window), false),
        );
        EndPaint(window, &paint);
    }
}

fn row_height(window: HWND, id: i32) -> Option<i32> {
    let height = match id {
        HOST | HOST_RIGHT => {
            return Some(host_height(window).min(255));
        }
        RESOLUTION | FRAMERATE | AUDIO_LAYOUT | DRAW_COLOR | DECODER | CODEC | THEME_STYLE
        | COLOR_MODE | PREFERENCE_SECTION => {
            if !unsafe { GetDlgItem(window, PREFERENCE_BACK) }.is_null()
                || !unsafe { GetDlgItem(window, QUALITY_BITRATE) }.is_null()
            {
                return Some(layout::scale(34, layout::dpi(window)).saturating_sub(6));
            }
            15
        }
        _ => return None,
    };
    let mut rect = RECT {
        bottom: height,
        ..Default::default()
    };
    (unsafe { MapDialogRect(window, &mut rect) } != 0).then_some(rect.bottom)
}

pub fn host_height(window: HWND) -> i32 {
    let height = if cards::tiled(window) {
        260
    } else if swiss() {
        144
    } else {
        132
    };
    layout::scale(height, layout::dpi(window))
}

pub fn refit_rows(window: HWND, ids: &[i32]) {
    for &id in ids {
        let Some(height) = row_height(window, id) else {
            continue;
        };
        unsafe {
            let control = GetDlgItem(window, id);
            if !matches!(id, HOST | HOST_RIGHT) {
                SendMessageW(control, CB_SETITEMHEIGHT, 0, height as isize);
                SendMessageW(control, CB_SETITEMHEIGHT, usize::MAX, height as isize);
                SetWindowSubclass(control, Some(combo_face_proc), 1, 0);
                InvalidateRect(control, ptr::null(), 0);
            }
        }
    }
}

pub fn paint_card_list(list: HWND, dc: HDC) {
    let mut bounds = RECT::default();
    if unsafe { GetClientRect(list, &mut bounds) } == 0 {
        return;
    }
    solid_rect(dc, &bounds, palette().background);
    let owner = unsafe { GetParent(list) };
    let id = unsafe { GetDlgCtrlID(list) };
    let offset = cards::offset(list);
    let count = super::combo(owner, id, LB_GETCOUNT, 0, 0).max(0) as usize;
    let height = host_height(owner);
    let top = (offset / height) as usize;
    let last = (bounds.bottom.max(0).saturating_add(offset) as usize).div_ceil(height as usize);
    let selected = super::combo(owner, id, LB_GETCURSEL, 0, 0);
    let focused = unsafe { GetFocus() == list };
    for row in top..count.min(last) {
        let y = row as i32 * height - offset;
        let mut state = 0;
        if selected == row as isize {
            state |= ODS_SELECTED;
            if focused {
                state |= ODS_FOCUS;
            }
        }
        paint_item(&DRAWITEMSTRUCT {
            CtlType: ODT_LISTBOX,
            CtlID: id as u32,
            itemID: row as u32,
            itemAction: ODA_DRAWENTIRE,
            itemState: state,
            hwndItem: list,
            hDC: dc,
            rcItem: RECT {
                top: y,
                bottom: y + height,
                ..bounds
            },
            itemData: 0,
        });
    }
}

unsafe extern "system" fn combo_face_proc(
    control: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    subclass_id: usize,
    _: usize,
) -> isize {
    match message {
        WM_PAINT => unsafe {
            let mut paint = PAINTSTRUCT::default();
            let hdc = BeginPaint(control, &mut paint);
            paint_combo_face(control, hdc);
            EndPaint(control, &paint);
            return 0;
        },
        WM_PRINTCLIENT => {
            paint_combo_face(control, wparam as HDC);
            return 0;
        }
        WM_ERASEBKGND => return 1,
        WM_NCDESTROY => unsafe {
            RemoveWindowSubclass(control, Some(combo_face_proc), subclass_id);
        },
        _ => {}
    }
    let result = unsafe { DefSubclassProc(control, message, wparam, lparam) };
    if matches!(
        message,
        WM_ENABLE | WM_SETFOCUS | WM_KILLFOCUS | WM_SETFONT | CB_SETCURSEL | CB_RESETCONTENT
    ) {
        unsafe { InvalidateRect(control, ptr::null(), 0) };
    }
    result
}

fn paint_combo_face(control: HWND, hdc: HDC) {
    let mut rect = RECT::default();
    if hdc.is_null() || unsafe { GetClientRect(control, &mut rect) } == 0 {
        return;
    }
    let palette = palette();
    let focused = unsafe { GetFocus() } == control;
    let enabled = unsafe { IsWindowEnabled(control) } != 0;
    solid_rect(hdc, &rect, palette.background);
    box_fill(
        hdc,
        rect,
        palette.surface,
        if focused {
            palette.focus
        } else {
            palette.border
        },
        corner(8),
    );
    let height = rect.bottom - rect.top;
    let arrow_x = rect.right - height / 3;
    let arrow_y = (rect.top + rect.bottom) / 2;
    let radius = (height / 10).max(3);
    let old_pen = unsafe { SelectObject(hdc, GetStockObject(DC_PEN)) };
    unsafe {
        SetDCPenColor(hdc, colorref(palette.muted));
        MoveToEx(hdc, arrow_x - radius, arrow_y - 1, ptr::null_mut());
        LineTo(hdc, arrow_x, arrow_y + radius - 1);
        LineTo(hdc, arrow_x + radius + 1, arrow_y - 2);
        SelectObject(hdc, old_pen);
    }
    let index = unsafe { SendMessageW(control, CB_GETCURSEL, 0, 0) };
    if let Ok(index) = usize::try_from(index)
        && let Some(label) = control_item_text(control, index, CB_GETLBTEXTLEN, CB_GETLBTEXT)
    {
        let font = unsafe { SelectObject(hdc, SendMessageW(control, WM_GETFONT, 0, 0) as HFONT) };
        let mode = unsafe { SetBkMode(hdc, TRANSPARENT as i32) };
        rect.left += (height / 4).max(6);
        rect.right = arrow_x - 2 * radius;
        paint_text(
            hdc,
            rect,
            &label,
            if enabled { palette.text } else { palette.muted },
            DT_LEFT,
        );
        unsafe {
            SetBkMode(hdc, mode);
            SelectObject(hdc, font);
        }
    }
}

fn paint_fields(window: HWND, ids: &[i32], toolbar: bool) {
    let palette = palette();
    unsafe {
        let mut paint = PAINTSTRUCT::default();
        let hdc = BeginPaint(window, &mut paint);
        if toolbar {
            let mut header = RECT::default();
            GetClientRect(window, &mut header);
            header.bottom = layout::header_height(window, header.right);
            solid_rect(hdc, &header, palette.toolbar);
            header.top = header.bottom - 1;
            solid_rect(hdc, &header, palette.toolbar_border);

            let dpi = layout::dpi(window);
            if IsWindowVisible(GetDlgItem(window, SEARCH)) != 0 {
                let mut label = RECT::default();
                let mut discover = RECT::default();
                GetWindowRect(GetDlgItem(window, SEARCH_LABEL), &mut label);
                GetWindowRect(GetDlgItem(window, SEARCH_DISCOVER), &mut discover);
                let inset = layout::scale(8, dpi);
                label.left -= inset;
                label.top -= inset;
                label.right = discover.right + layout::scale(1, dpi);
                label.bottom = discover.bottom + layout::scale(1, dpi);
                MapWindowPoints(ptr::null_mut(), window, (&mut label as *mut RECT).cast(), 2);
                let focused = GetFocus() == GetDlgItem(window, SEARCH);
                box_fill(
                    hdc,
                    label,
                    palette.background,
                    if focused {
                        palette.focus
                    } else {
                        palette.border
                    },
                    ui_radius(dpi, false),
                );
            }

            let mut mode = RECT::default();
            GetWindowRect(GetDlgItem(window, WORK_MODE), &mut mode);
            let x = mode.right + layout::scale(10, dpi);
            mode.left = x;
            mode.right = x + 1;
            let inset = layout::scale(6, dpi);
            mode.top += inset;
            mode.bottom -= inset;
            MapWindowPoints(ptr::null_mut(), window, (&mut mode as *mut RECT).cast(), 2);
            solid_rect(hdc, &mode, palette.border);
        } else if !GetDlgItem(window, PREFERENCE_TITLE).is_null() {
            paint_preferences_surface(window, hdc, palette);
        }
        let mut margin = RECT {
            right: 3,
            bottom: 2,
            ..Default::default()
        };
        MapDialogRect(window, &mut margin);
        for &id in ids {
            if toolbar {
                break;
            }
            let mut rect = RECT::default();
            let field = GetDlgItem(window, id);
            if IsWindowVisible(field) != 0 && GetWindowRect(field, &mut rect) != 0 {
                MapWindowPoints(
                    ptr::null_mut(),
                    window,
                    (&mut rect as *mut RECT).cast::<POINT>(),
                    2,
                );
                rect.left -= margin.right;
                rect.right += margin.right;
                rect.top -= margin.bottom;
                rect.bottom += margin.bottom;
                box_fill(hdc, rect, palette.surface, palette.border, corner(8));
            }
        }
        EndPaint(window, &paint);
    }
}

fn paint_preferences_surface(window: HWND, dc: HDC, palette: &Palette) {
    let metrics = settings_view::PageLayout::from_window(window);
    let dpi = layout::dpi(window);
    let px = |value| layout::scale(value, dpi);
    let header = RECT {
        left: 0,
        top: 0,
        right: px(metrics.width),
        bottom: px(metrics.header),
    };
    solid_rect(dc, &header, palette.toolbar);
    solid_rect(
        dc,
        &RECT {
            top: header.bottom - 1,
            ..header
        },
        palette.toolbar_border,
    );
    let footer = RECT {
        top: px(metrics.footer),
        bottom: px(metrics.height),
        ..header
    };
    solid_rect(dc, &footer, palette.toolbar);
    solid_rect(
        dc,
        &RECT {
            bottom: footer.top + 1,
            ..footer
        },
        palette.toolbar_border,
    );
    unsafe { SetBkMode(dc, TRANSPARENT as i32) };
    with_ui_font(dc, dpi, 17, 500, || {
        paint_text(dc, header, "Настройки", palette.text, DT_CENTER)
    });
    let page = settings_view::active_page(window);
    let draw_card = |[x, y, w, h]: [i32; 4], title| {
        let card = RECT {
            left: px(x),
            top: px(y),
            right: px(x + w),
            bottom: px(y + h),
        };
        box_fill(
            dc,
            card,
            palette.surface,
            palette.border,
            ui_radius(dpi, true),
        );
        if swiss() {
            solid_rect(
                dc,
                &RECT {
                    left: card.left + px(14),
                    right: card.left + px(42),
                    bottom: card.top + px(2),
                    ..card
                },
                palette.selection_line,
            );
        }
        let heading = RECT {
            left: card.left + px(14),
            top: card.top + px(10),
            right: card.right - px(14),
            bottom: card.top + px(34),
        };
        with_ui_font(dc, dpi, if swiss() { 16 } else { 15 }, 600, || {
            paint_text(dc, heading, title, palette.text, DT_LEFT);
        });
    };
    draw_card(
        metrics.card(page),
        settings_view::PageLayout::card_title(page),
    );
    if let Some(card) = metrics.secondary_card(page) {
        draw_card(card, "Изображение и декодирование");
        let dpi = layout::dpi(window);
        let description = RECT {
            left: px(metrics.content + 14),
            top: px(metrics.body + 36),
            right: px(metrics.content + metrics.body_width - 14),
            bottom: px(metrics.body + 56),
        };
        with_ui_font(dc, dpi, 12, 400, || {
            paint_text(
                dc,
                description,
                "Разрешение и FPS применяются при следующем подключении.",
                palette.muted,
                DT_LEFT,
            );
        });
    }
}

pub fn install_preference_switches(window: HWND) {
    for id in [
        AUDIO,
        VIEW_ONLY,
        PIP,
        FULLSCREEN,
        STRETCH,
        BEAM_BUTTON_VISIBLE,
        DRAW_ERASER,
        ADAPTIVE_NETWORK,
        AUTO_DISCOVERY,
        UPDATE_AUTOCHECK,
        UPDATE_AUTOINSTALL,
    ] {
        unsafe { SetWindowSubclass(GetDlgItem(window, id), Some(switch_proc), 2, 0) };
    }
}

unsafe extern "system" fn switch_proc(
    control: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    id: usize,
    _: usize,
) -> isize {
    match message {
        WM_PAINT => unsafe {
            let mut paint = PAINTSTRUCT::default();
            let dc = BeginPaint(control, &mut paint);
            paint_switch(control, dc);
            EndPaint(control, &paint);
            return 0;
        },
        WM_PRINTCLIENT => {
            paint_switch(control, wparam as HDC);
            return 0;
        }
        WM_NCDESTROY => unsafe {
            RemoveWindowSubclass(control, Some(switch_proc), id);
        },
        _ => {}
    }
    let result = unsafe { DefSubclassProc(control, message, wparam, lparam) };
    if matches!(
        message,
        WM_ENABLE | WM_SETFOCUS | WM_KILLFOCUS | WM_LBUTTONUP | WM_KEYUP | BM_SETCHECK
    ) {
        unsafe { InvalidateRect(control, ptr::null(), 0) };
    }
    result
}

fn paint_switch(control: HWND, dc: HDC) {
    let mut area = RECT::default();
    if dc.is_null() || unsafe { GetClientRect(control, &mut area) } == 0 {
        return;
    }
    let palette = palette();
    let dpi = layout::dpi(control);
    let px = |value| layout::scale(value, dpi);
    let enabled = unsafe { IsWindowEnabled(control) } != 0;
    let active = unsafe { SendMessageW(control, BM_GETCHECK, 0, 0) } == BST_CHECKED as isize;
    let focused = unsafe { GetFocus() } == control;
    solid_rect(dc, &area, palette.surface);
    if focused {
        box_fill(
            dc,
            area,
            palette.surface,
            palette.focus,
            ui_radius(dpi, false),
        );
    }
    let track = RECT {
        left: area.right - px(42),
        right: area.right - px(8),
        top: (area.bottom - px(20)) / 2,
        bottom: (area.bottom + px(20)) / 2,
    };
    let tint = if active && enabled {
        palette.primary
    } else {
        palette.border
    };
    box_fill(dc, track, tint, tint, ui_radius(dpi, false));
    let thumb = RECT {
        left: track.left + px(if active { 17 } else { 3 }),
        top: track.top + px(3),
        right: track.left + px(if active { 31 } else { 17 }),
        bottom: track.bottom - px(3),
    };
    let thumb_ink = if active && enabled {
        palette.primary_text
    } else {
        palette.muted
    };
    box_fill(dc, thumb, thumb_ink, thumb_ink, ui_radius(dpi, false));
    area.left += px(8);
    area.right = track.left - px(8);
    unsafe { SetBkMode(dc, TRANSPARENT as i32) };
    with_ui_font(dc, dpi, 13, 400, || {
        paint_text(
            dc,
            area,
            &window_text(control),
            if enabled { palette.text } else { palette.muted },
            DT_LEFT,
        );
    });
}

fn paint_item(item: &DRAWITEMSTRUCT) {
    let hdc = item.hDC;
    let palette = palette();
    let old_font =
        unsafe { SelectObject(hdc, SendMessageW(item.hwndItem, WM_GETFONT, 0, 0) as HFONT) };
    unsafe { SetBkMode(hdc, TRANSPARENT as i32) };
    match item.CtlID as i32 {
        TITLE => paint_title(item),
        SEARCH_LABEL => {
            icons::paint(
                hdc,
                item.rcItem,
                Icon::Search,
                palette.muted,
                palette.background,
            );
        }
        LOADING_VIEW => paint_loading(item),
        DISPLAY_TITLE => {
            let dpi = layout::dpi(unsafe { GetParent(item.hwndItem) });
            solid_rect(hdc, &item.rcItem, palette.toolbar);
            with_ui_font(hdc, dpi, 17, 500, || {
                paint_text(
                    hdc,
                    item.rcItem,
                    &window_text(item.hwndItem),
                    palette.text,
                    DT_CENTER,
                );
            });
        }
        COMPUTERS_LABEL => paint_computers(item),
        FOOTER => paint_footer(item),
        PREFERENCE_TITLE | PREFERENCE_PROFILE => {
            let title = item.CtlID as i32 == PREFERENCE_TITLE;
            let dpi = layout::dpi(unsafe { GetParent(item.hwndItem) });
            solid_rect(hdc, &item.rcItem, palette.background);
            with_ui_font(
                hdc,
                dpi,
                if title {
                    if swiss() { 28 } else { 19 }
                } else {
                    12
                },
                if title { 600 } else { 400 },
                || {
                    paint_text(
                        hdc,
                        item.rcItem,
                        &window_text(item.hwndItem),
                        if title { palette.text } else { palette.muted },
                        DT_LEFT,
                    )
                },
            );
        }
        RESOLUTION_LABEL | FPS_LABEL => {
            let owner = unsafe { GetParent(item.hwndItem) };
            let popup = !unsafe { GetDlgItem(owner, QUALITY_BITRATE) }.is_null();
            solid_rect(
                hdc,
                &item.rcItem,
                if popup {
                    palette.toolbar
                } else {
                    palette.surface
                },
            );
            with_ui_font(hdc, layout::dpi(owner), 13, 600, || {
                paint_text(
                    hdc,
                    item.rcItem,
                    &window_text(item.hwndItem),
                    palette.text,
                    DT_LEFT,
                );
            });
        }
        PREFERENCE_VERSION | QUALITY_BITRATE => {
            solid_rect(hdc, &item.rcItem, palette.toolbar);
            paint_text(
                hdc,
                item.rcItem,
                &window_text(item.hwndItem),
                palette.muted,
                if item.CtlID as i32 == PREFERENCE_VERSION {
                    DT_RIGHT
                } else {
                    DT_LEFT
                },
            );
        }
        HOST | HOST_RIGHT => paint_host(item),
        RESOLUTION | FRAMERATE | AUDIO_LAYOUT | DRAW_COLOR | DECODER | CODEC | THEME_STYLE
        | COLOR_MODE | PREFERENCE_SECTION => paint_dropdown(item),
        _ if item.CtlType == ODT_BUTTON => paint_button(item),
        _ => {}
    }
    unsafe { SelectObject(hdc, old_font) };
}

fn ui_radius(dpi: i32, large: bool) -> i32 {
    let dp = match (swiss(), large) {
        (true, true) => 8,
        (true, false) => 6,
        (false, true) => 28,
        (false, false) => 16,
    };
    layout::scale(dp, dpi)
}

fn with_ui_font(hdc: HDC, dpi: i32, size: i32, weight: i32, paint: impl FnOnce()) {
    let height = layout::scale(size, dpi);
    let font = UI_FONTS.with_borrow_mut(|fonts| {
        *fonts.entry((height, weight)).or_insert_with(|| unsafe {
            CreateFontW(
                -height,
                0,
                0,
                0,
                weight,
                0,
                0,
                0,
                DEFAULT_CHARSET as u32,
                OUT_DEFAULT_PRECIS as u32,
                CLIP_DEFAULT_PRECIS as u32,
                CLEARTYPE_QUALITY as u32,
                DEFAULT_PITCH as u32,
                wide(Font::family()).as_ptr(),
            )
        })
    });
    if font.is_null() {
        paint();
        return;
    }
    let old = unsafe { SelectObject(hdc, font) };
    paint();
    unsafe { SelectObject(hdc, old) };
}

fn text_width(hdc: HDC, text: &str) -> i32 {
    let buffer = wide(text);
    let mut size = SIZE::default();
    unsafe { GetTextExtentPoint32W(hdc, buffer.as_ptr(), buffer.len() as i32 - 1, &mut size) };
    size.cx
}

pub fn paint_scene_background(window: HWND, dc: HDC) {
    let mut bounds = RECT::default();
    if !dc.is_null() && unsafe { GetClientRect(window, &mut bounds) } != 0 {
        solid_rect(dc, &bounds, palette().background);
    }
}

pub fn paint_screen(
    item: &DRAWITEMSTRUCT,
    index: usize,
    app: &beam_protocol::applist::App,
    desktop: &[scenes::Monitor],
    request: Option<scenes::RequestedMode>,
) {
    let dc = item.hDC;
    let dp = layout::dpi(item.hwndItem);
    let px = |value| layout::scale(value, dp);
    let palette = palette();
    let area = item.rcItem;
    let active = item.itemState & (ODS_FOCUS | ODS_HOTLIGHT | ODS_SELECTED) != 0;
    solid_rect(dc, &area, palette.background);
    box_fill(
        dc,
        area,
        if active {
            palette.hover
        } else {
            palette.surface
        },
        if active {
            palette.focus
        } else {
            palette.border
        },
        ui_radius(dp, true),
    );
    unsafe { SetBkMode(dc, TRANSPARENT as i32) };
    let map = RECT {
        left: area.left + px(12),
        right: area.right - px(12),
        top: area.top + px(12),
        bottom: area.top + px(144),
    };
    box_fill(
        dc,
        map,
        palette.monitor,
        palette.monitor,
        ui_radius(dp, false),
    );
    if app.virtual_display == 1 {
        let w = px(150).min(map.right - map.left);
        let h = px(84);
        let v = RECT {
            left: (map.left + map.right - w) / 2,
            right: (map.left + map.right + w) / 2,
            top: (map.top + map.bottom - h) / 2,
            bottom: (map.top + map.bottom + h) / 2,
        };
        box_fill(dc, v, palette.feature, palette.focus, px(12));
        let (resolution, rate) = match request {
            Some(mode) => (format!("{}p", mode.height), format!("{} Гц", mode.fps)),
            None => ("Beam".to_owned(), String::new()),
        };
        let row = RECT {
            top: v.top + px(12),
            bottom: v.top + px(50),
            ..v
        };
        with_ui_font(dc, dp, 26, 600, || {
            paint_text(dc, row, &resolution, palette.feature_text, DT_CENTER)
        });
        let row = RECT {
            top: row.bottom,
            bottom: v.bottom - px(6),
            ..row
        };
        with_ui_font(dc, dp, 13, 400, || {
            paint_text(dc, row, &rate, palette.feature_text, DT_CENTER)
        });
    } else {
        paint_monitor_map(dc, map, dp, index, desktop);
    }
    let left = area.left + px(16);
    let right = area.right - px(16);
    let caption = scenes::screen_title(app);
    let top = area.top + px(156);
    let mut line = RECT {
        left,
        right,
        top,
        bottom: top + px(24),
    };
    with_ui_font(dc, dp, 18, 600, || {
        let title_width = text_width(dc, &caption);
        if app.primary != 0 {
            let badge_left = (line.left + title_width + px(8)).min(line.right - px(68));
            let badge = RECT {
                left: badge_left,
                right: badge_left + px(68),
                top: line.top + px(2),
                bottom: line.bottom - px(2),
            };
            line.right = badge.left - px(4);
            box_fill(
                dc,
                badge,
                palette.feature,
                palette.feature,
                ui_radius(dp, false),
            );
            with_ui_font(dc, dp, 11, 500, || {
                paint_text(dc, badge, "основной", palette.feature_text, DT_CENTER)
            });
        }
        paint_text(dc, line, &caption, palette.text, DT_LEFT);
    });
    let descriptor = if app.virtual_display == 1 {
        "Создаётся для сеанса"
    } else if app.display_name.is_empty() {
        "Монитор"
    } else {
        &app.display_name
    };
    line.right = right;
    line.top = line.bottom + px(3);
    line.bottom = line.top + px(18);
    with_ui_font(dc, dp, 13, 400, || {
        paint_text(dc, line, descriptor, palette.muted, DT_LEFT)
    });
    let mode = if app.virtual_display == 1 {
        request.map_or_else(String::new, |mode| {
            format!("{} × {}  ·  {} Гц", mode.width, mode.height, mode.fps)
        })
    } else if app.width == 0 || app.height == 0 {
        String::new()
    } else if app.refresh > 0 {
        format!("{} × {}  ·  {} Гц", app.width, app.height, app.refresh)
    } else {
        format!("{} × {}", app.width, app.height)
    };
    line.top = line.bottom + px(3);
    line.bottom = line.top + px(18);
    with_ui_font(dc, dp, 13, 400, || {
        paint_text(dc, line, &mode, palette.muted, DT_LEFT)
    });
}

fn paint_monitor_map(dc: HDC, area: RECT, dp: i32, index: usize, desktop: &[scenes::Monitor]) {
    let palette = palette();
    let px = |value| layout::scale(value, dp);
    if desktop.is_empty() {
        let monitor = icons::center(area, px(52));
        icons::paint(dc, monitor, Icon::Monitor, palette.focus, palette.monitor);
        return;
    }
    let left = desktop.iter().map(|d| d.x).min().unwrap_or_default();
    let top = desktop.iter().map(|d| d.y).min().unwrap_or_default();
    let right = desktop.iter().map(|d| d.x + d.width).max().unwrap_or(1);
    let bottom = desktop.iter().map(|d| d.y + d.height).max().unwrap_or(1);
    let span_x = (right - left).max(1) as f64;
    let span_y = (bottom - top).max(1) as f64;
    let w = f64::from((area.right - area.left - px(28)).max(1));
    let h = f64::from((area.bottom - area.top - px(28)).max(1));
    let ratio = (w / span_x).min(h / span_y);
    let offset_x = (w - span_x * ratio) / 2.0 + f64::from(area.left + px(14));
    let offset_y = (h - span_y * ratio) / 2.0 + f64::from(area.top + px(14));
    let saved = unsafe { SaveDC(dc) };
    if saved != 0 {
        unsafe { IntersectClipRect(dc, area.left, area.top, area.right, area.bottom) };
    }
    for (number, display) in desktop.iter().enumerate() {
        let x = (offset_x + (display.x - left) as f64 * ratio).round() as i32 + px(2);
        let y = (offset_y + (display.y - top) as f64 * ratio).round() as i32 + px(2);
        let width = ((display.width as f64 * ratio).round() as i32 - px(4)).max(px(4));
        let height = ((display.height as f64 * ratio).round() as i32 - px(4)).max(px(4));
        let rect = RECT {
            left: x,
            top: y,
            right: x + width,
            bottom: y + height,
        };
        let selected = display.index == index;
        box_fill(
            dc,
            rect,
            if selected {
                palette.primary
            } else {
                palette.hover
            },
            if selected {
                palette.focus
            } else {
                palette.border
            },
            ui_radius(dp, false),
        );
        // Very small rectangles are still drawn, but don't cover nearby
        // monitors with a label that cannot fit.
        if width >= px(14) && height >= px(14) {
            let digits = display.number.unwrap_or((number + 1) as u32).to_string();
            let size = (height * 96 / dp * 42 / 100).clamp(10, 26);
            with_ui_font(dc, dp, size, 600, || {
                paint_text(
                    dc,
                    rect,
                    &digits,
                    if selected {
                        palette.primary_text
                    } else {
                        palette.muted
                    },
                    DT_CENTER,
                )
            });
        }
    }
    if saved != 0 {
        unsafe { RestoreDC(dc, saved) };
    }
}

fn paint_loading(item: &DRAWITEMSTRUCT) {
    let dc = item.hDC;
    let dpi = layout::dpi(item.hwndItem);
    let px = |value| layout::scale(value, dpi);
    let palette = palette();
    let area = item.rcItem;
    let center = (area.left + area.right) / 2;
    let y = (area.top + area.bottom) / 2;
    solid_rect(dc, &area, palette.background);
    unsafe { SetBkMode(dc, TRANSPARENT as i32) };
    static CLOCK: OnceLock<std::time::Instant> = OnceLock::new();
    let phase = (CLOCK
        .get_or_init(std::time::Instant::now)
        .elapsed()
        .as_millis()
        / 80
        % 12) as usize;
    for step in 0..12 {
        let angle = (step as f32 * std::f32::consts::TAU) / 12.0;
        let x = center + (angle.cos() * px(22) as f32).round() as i32;
        let dot_y = y - px(66) + (angle.sin() * px(22) as f32).round() as i32;
        let r = px(3).max(1);
        let fade = (step + 12 - phase) % 12;
        let tint = icons::mix(
            palette.background,
            palette.primary,
            45 + ((11 - fade) * 19) as u32,
        );
        box_fill(
            dc,
            RECT {
                left: x - r,
                right: x + r,
                top: dot_y - r,
                bottom: dot_y + r,
            },
            tint,
            tint,
            r * 2,
        );
    }
    let text = window_text(item.hwndItem);
    let mut fields = text.splitn(3, '\t');
    let title = fields.next().unwrap_or_default();
    let stage = fields.next().unwrap_or_default();
    let hint = fields.next().unwrap_or_default();
    let line = RECT {
        left: area.left + px(28),
        right: area.right - px(28),
        top: y - px(26),
        bottom: y + px(15),
    };
    with_ui_font(dc, dpi, 26, 600, || {
        paint_text(dc, line, title, palette.text, DT_CENTER)
    });
    let sub = RECT {
        top: y + px(20),
        bottom: y + px(48),
        ..line
    };
    with_ui_font(dc, dpi, 14, 400, || {
        paint_text(dc, sub, stage, palette.muted, DT_CENTER)
    });
    let footer = RECT {
        top: area.bottom - px(65),
        bottom: area.bottom - px(35),
        ..line
    };
    with_ui_font(dc, dpi, 13, 400, || {
        paint_text(dc, footer, hint, palette.muted, DT_CENTER)
    });
}

fn paint_title(item: &DRAWITEMSTRUCT) {
    let area = item.rcItem;
    let hdc = item.hDC;
    let palette = palette();
    let dpi = layout::dpi(unsafe { GetParent(item.hwndItem) });
    let px = |value| layout::scale(value, dpi);
    solid_rect(hdc, &area, palette.toolbar);
    let size = px(26);
    unsafe {
        DrawIconEx(
            hdc,
            area.left,
            (area.top + area.bottom - size) / 2,
            icon(),
            size,
            size,
            0,
            ptr::null_mut(),
            DI_NORMAL,
        );
    }
    let mut label = RECT {
        left: area.left + px(34),
        ..area
    };
    let title = if swiss() { "BEAM" } else { "Beam" };
    with_ui_font(hdc, dpi, if swiss() { 24 } else { 21 }, 500, || {
        paint_text(hdc, label, title, palette.text, DT_LEFT);
        label.left += text_width(hdc, title) + px(9);
    });
    if swiss() && area.right - area.left >= px(180) {
        let center = (area.top + area.bottom) / 2;
        solid_rect(
            hdc,
            &RECT {
                left: label.left,
                top: center - px(14),
                right: label.left + 1,
                bottom: center + px(14),
            },
            palette.border,
        );
        label.left += px(9);
        with_ui_font(hdc, dpi, 10, 500, || {
            paint_text(hdc, label, "PROJECT BEAM", palette.muted, DT_LEFT)
        });
    }
}

fn paint_computers(item: &DRAWITEMSTRUCT) {
    let dc = item.hDC;
    let palette = palette();
    let dpi = layout::dpi(unsafe { GetParent(item.hwndItem) });
    let mut rect = item.rcItem;
    let label = window_text(item.hwndItem);
    let (title, count) = label.split_once('\t').unwrap_or((&label, ""));
    solid_rect(dc, &rect, palette.background);
    with_ui_font(dc, dpi, if swiss() { 27 } else { 23 }, 600, || {
        paint_text(dc, rect, title, palette.text, DT_LEFT);
        rect.left += text_width(dc, title) + layout::scale(8, dpi);
    });
    with_ui_font(dc, dpi, 12, 400, || {
        paint_text(dc, rect, count, palette.muted, DT_LEFT)
    });
}

fn paint_footer(item: &DRAWITEMSTRUCT) {
    let dc = item.hDC;
    let palette = palette();
    let dpi = layout::dpi(unsafe { GetParent(item.hwndItem) });
    let mut rect = item.rcItem;
    solid_rect(dc, &rect, palette.toolbar);
    solid_rect(
        dc,
        &RECT {
            bottom: rect.top + 1,
            ..rect
        },
        palette.border,
    );
    rect.left += layout::scale(20, dpi);
    rect.right -= layout::scale(20, dpi);
    with_ui_font(dc, dpi, 10, 400, || {
        paint_text(dc, rect, "PROJECT BEAM / DESKTOP", palette.muted, DT_LEFT);
        paint_text(dc, rect, env!("CARGO_PKG_VERSION"), palette.muted, DT_RIGHT);
    });
}

fn paint_host(item: &DRAWITEMSTRUCT) {
    let hdc = item.hDC;
    let palette = palette();
    solid_rect(hdc, &item.rcItem, palette.background);
    let Some(label) = list_text(item, LB_GETTEXTLEN, LB_GETTEXT) else {
        return;
    };
    let mut fields = label.splitn(5, '\t');
    let (Some(name), Some(address), Some(kind), Some(id), Some(ordinal)) = (
        fields.next(),
        fields.next(),
        fields.next(),
        fields.next(),
        fields.next(),
    ) else {
        return;
    };
    monitor::snapshot(id, |status| {
        paint_host_card(item, name, address, kind, ordinal, status)
    });
}

fn paint_host_card(
    item: &DRAWITEMSTRUCT,
    name: &str,
    address: &str,
    kind: &str,
    ordinal: &str,
    status: Option<&monitor::Status>,
) {
    let hdc = item.hDC;
    let palette = palette();
    let owner = unsafe { GetParent(item.hwndItem) };
    let dpi = layout::dpi(owner);
    let px = |value| layout::scale(value, dpi);
    let tile = cards::tiled(owner);
    let found = kind == "found" || matches!(status, Some(monitor::Status::NeedsSignIn));
    let selected = item.itemState & ODS_SELECTED != 0;
    let highlight = if selected && item.itemState & ODS_FOCUS != 0 {
        255
    } else {
        cards::hover_alpha(item.hwndItem, item.itemID)
    };
    let emphasized = highlight != 0;
    let unreachable = matches!(status, Some(monitor::Status::Unreachable));
    let online = match status {
        Some(monitor::Status::Online(info)) => Some(info),
        _ => None,
    };
    let ready =
        selected && unsafe { GetWindowLongPtrW(GetDlgItem(owner, IDOK), GWLP_USERDATA) != 0 };
    let faded = |color| {
        if unreachable {
            icons::mix(
                palette.background,
                color,
                if emphasized { 224 } else { 173 },
            )
        } else {
            color
        }
    };
    let cards::Geometry {
        card,
        preview,
        action,
        more,
    } = cards::Geometry::new(item.hwndItem, item.rcItem);
    let background = faded(icons::mix(palette.surface, palette.hover, highlight));
    let border = faded(icons::mix(palette.border, palette.focus, highlight));
    let ink = faded(palette.text);
    let muted = faded(palette.muted);
    box_fill(hdc, card, background, border, ui_radius(dpi, true));
    let (button, state, badge, tint, placeholder) = if unreachable {
        (
            "Повторить",
            "Не в сети",
            "НЕ В СЕТИ",
            palette.offline,
            "Не в сети",
        )
    } else if found {
        (
            "Войти",
            "Нужен вход",
            "НУЖЕН ВХОД",
            palette.warning,
            "Нужен вход",
        )
    } else if online.is_some_and(|info| info.busy) {
        (
            "Подключиться",
            "В сети",
            "В СЕТИ",
            palette.online,
            "Идёт сеанс",
        )
    } else if online.is_some() || ready {
        (
            "Подключиться",
            "В сети",
            "В СЕТИ",
            palette.online,
            "Превью экрана",
        )
    } else if kind == "internet" {
        (
            "Подключить по ID",
            "Beam Connect",
            "ИНТЕРНЕТ",
            palette.offline,
            "Превью экрана",
        )
    } else {
        (
            "Подключиться",
            "Проверка…",
            "ПРОВЕРКА",
            palette.offline,
            "Превью экрана",
        )
    };
    if tile {
        let line = card.top + px(40);
        solid_rect(
            hdc,
            &RECT {
                left: card.left + 1,
                top: line,
                right: card.right - 1,
                bottom: line + 1,
            },
            faded(palette.border),
        );
        let header = RECT {
            left: card.left + px(18),
            top: card.top + px(10),
            right: card.right - px(18),
            bottom: card.top + px(30),
        };
        with_ui_font(hdc, dpi, 10, 400, || {
            paint_text(hdc, header, &format!("{ordinal} / BEAM"), muted, DT_LEFT);
            paint_text(hdc, header, badge, faded(tint), DT_RIGHT);
        });
    }
    if swiss() && emphasized {
        solid_rect(
            hdc,
            &RECT {
                left: card.left + px(18),
                top: card.top,
                right: card.left + px(46),
                bottom: card.top + px(2),
            },
            palette.selection_line,
        );
    }
    let shade = faded(if swiss() {
        palette.monitor
    } else {
        palette.background
    });
    box_fill(hdc, preview, shade, shade, ui_radius(dpi, false));
    if let Some(thumbnail) = online.and_then(|info| info.thumbnail.as_ref()) {
        let saved = unsafe { SaveDC(hdc) };
        let radius = ui_radius(dpi, false);
        let region = unsafe {
            CreateRoundRectRgn(
                preview.left,
                preview.top,
                preview.right,
                preview.bottom,
                radius,
                radius,
            )
        };
        if saved != 0 && !region.is_null() {
            unsafe { ExtSelectClipRgn(hdc, region, RGN_AND) };
            thumbnail.paint(hdc, preview);
        }
        unsafe {
            if !region.is_null() {
                DeleteObject(region);
            }
            if saved != 0 {
                RestoreDC(hdc, saved);
            }
        }
    } else {
        let mut icon_area = icons::center(preview, px(32));
        icon_area.top -= px(8);
        icon_area.bottom -= px(8);
        icons::paint(
            hdc,
            icon_area,
            if unreachable {
                Icon::Sleep
            } else {
                Icon::Monitor
            },
            icons::mix(shade, muted, if unreachable { 220 } else { 135 }),
            shade,
        );
        let label = RECT {
            left: preview.left + px(4),
            top: icon_area.bottom + px(2),
            right: preview.right - px(4),
            bottom: icon_area.bottom + px(17),
        };
        with_ui_font(hdc, dpi, 10, 400, || {
            paint_text(hdc, label, placeholder, muted, DT_CENTER)
        });
    }

    let left = preview.right + px(16);
    let column_height = if online.is_some() { 86 } else { 66 };
    let top = if tile {
        preview.top
    } else {
        card.top + (card.bottom - card.top - px(column_height)) / 2
    };
    let title_size = if swiss() { 22 } else { 18 };
    let title_h = if swiss() { 28 } else { 23 };
    let dot = RECT {
        left,
        top: top + px((title_h - 9) / 2),
        right: left + px(9),
        bottom: top + px((title_h - 9) / 2 + 9),
    };
    box_fill(hdc, dot, faded(tint), faded(tint), px(9));
    let right = if tile {
        card.right - px(18)
    } else {
        action.left - px(16)
    };
    let mut line = RECT {
        left: left + px(17),
        right,
        top,
        bottom: top + px(title_h),
    };
    with_ui_font(hdc, dpi, title_size, 600, || {
        paint_text(hdc, line, name, ink, DT_LEFT)
    });
    line.left = left;
    line.top = line.bottom + px(2);
    line.bottom = line.top + px(18);
    let address_line = if address.is_empty() {
        state.to_owned()
    } else {
        format!("{state}  ·  {address}")
    };
    with_ui_font(hdc, dpi, 12, 400, || {
        paint_text(hdc, line, &address_line, muted, DT_LEFT)
    });
    line.top = line.bottom + px(1);
    line.bottom = line.top + px(18);
    let response = online.map_or_else(
        || "Ответ: —".to_owned(),
        |info| {
            let activity = if info.busy {
                "Сеанс активен"
            } else {
                "Готов к подключению"
            };
            format!("Ответ: {} мс  ·  {activity}", info.response_ms)
        },
    );
    with_ui_font(hdc, dpi, 12, 400, || {
        paint_text(
            hdc,
            line,
            &response,
            if online.is_some_and(|value| value.response_ms >= 150) {
                palette.warning
            } else {
                muted
            },
            DT_LEFT,
        )
    });
    if let Some(info) = online {
        line.top = line.bottom + px(1);
        line.bottom = line.top + px(17);
        let mut details = info.controls.to_owned();
        if let Some((count, refresh)) = info.displays {
            details.push_str(&format!("  ·  Экранов: {count}"));
            if refresh > 0 {
                details.push_str(&format!("  ·  {refresh} Гц"));
            }
        }
        with_ui_font(hdc, dpi, 11, 400, || {
            paint_text(hdc, line, &details, muted, DT_LEFT)
        });
    }

    let primary = !unreachable && unsafe { IsWindowEnabled(item.hwndItem) != 0 };
    let action_surface = faded(if primary {
        palette.primary
    } else {
        palette.background
    });
    box_fill(
        hdc,
        action,
        action_surface,
        if primary {
            action_surface
        } else {
            faded(palette.border)
        },
        ui_radius(dpi, false),
    );
    with_ui_font(hdc, dpi, 13, 500, || {
        paint_text(
            hdc,
            action,
            button,
            if primary { palette.primary_text } else { muted },
            DT_CENTER,
        )
    });
    if swiss() {
        box_fill(
            hdc,
            more,
            background,
            faded(palette.border),
            ui_radius(dpi, false),
        );
    }
    icons::paint(
        hdc,
        icons::center(more, px(20)),
        Icon::More,
        muted,
        background,
    );
}

fn paint_dropdown(item: &DRAWITEMSTRUCT) {
    let hdc = item.hDC;
    let palette = palette();
    let selected = item.itemState & (ODS_SELECTED | ODS_FOCUS) != 0;
    solid_rect(
        hdc,
        &item.rcItem,
        if selected {
            palette.selected
        } else {
            palette.surface
        },
    );
    if let Some(label) = list_text(item, CB_GETLBTEXTLEN, CB_GETLBTEXT) {
        let mut label_rect = item.rcItem;
        label_rect.left += 7;
        label_rect.right -= 4;
        paint_text(hdc, label_rect, &label, palette.text, DT_LEFT);
    }
}

fn paint_button(item: &DRAWITEMSTRUCT) {
    let owner = unsafe { GetParent(item.hwndItem) };
    if let Some(slider) = settings_view::slider(item.CtlID as i32) {
        let palette = palette();
        let dpi = layout::dpi(owner);
        let px = |value| layout::scale(value, dpi);
        let rect = item.rcItem;
        let dc = item.hDC;
        solid_rect(dc, &rect, palette.surface);
        let center = (rect.top + rect.bottom) / 2;
        let left = rect.left + px(8);
        let right = rect.right - px(8);
        let position = left + ((right - left) as f32 * slider.fraction(owner)).round() as i32;
        let rail = RECT {
            left,
            right,
            top: center - px(2),
            bottom: center + px(2),
        };
        box_fill(dc, rail, palette.border, palette.border, px(4));
        let color = if item.itemState & ODS_DISABLED != 0 {
            palette.offline
        } else {
            palette.primary
        };
        if position > left {
            box_fill(
                dc,
                RECT {
                    right: position,
                    ..rail
                },
                color,
                color,
                px(4),
            );
        }
        let knob = RECT {
            left: position - px(7),
            right: position + px(7),
            top: center - px(7),
            bottom: center + px(7),
        };
        box_fill(
            dc,
            knob,
            color,
            if item.itemState & ODS_FOCUS != 0 {
                palette.text
            } else {
                color
            },
            px(14),
        );
        return;
    }
    if item.CtlID as i32 == QUALITY_MORE {
        let palette = palette();
        let dpi = layout::dpi(owner);
        let background = if item.itemState & (ODS_FOCUS | ODS_SELECTED) != 0 {
            palette.hover
        } else {
            palette.toolbar
        };
        solid_rect(item.hDC, &item.rcItem, background);
        with_ui_font(item.hDC, dpi, 12, 500, || {
            paint_text(
                item.hDC,
                item.rcItem,
                &window_text(item.hwndItem),
                palette.feature_text,
                DT_LEFT,
            )
        });
        return;
    }
    if !unsafe { GetDlgItem(owner, SEARCH) }.is_null() {
        paint_launcher_button(item, layout::dpi(owner));
        return;
    }
    let palette = palette();
    let title = window_text(item.hwndItem);
    let focused = item.itemState & ODS_FOCUS != 0;
    let pressed = item.itemState & ODS_SELECTED != 0;
    if let Some(active) = preferences_page_active(owner, item.CtlID as i32) {
        let dpi = layout::dpi(owner);
        let px = |value| layout::scale(value, dpi);
        let area = item.rcItem;
        let dc = item.hDC;
        let background = if active {
            palette.feature
        } else if pressed {
            palette.hover
        } else {
            palette.background
        };
        solid_rect(dc, &area, palette.background);
        if active || focused || pressed {
            box_fill(
                dc,
                area,
                background,
                if focused { palette.focus } else { background },
                ui_radius(dpi, false),
            );
        }
        let icon = match item.CtlID as i32 {
            VIDEO_TAB => Icon::Monitor,
            SOUND_TAB => Icon::Sound,
            INPUT_TAB | super::DRAW_TAB => Icon::Control,
            SESSION_TAB => Icon::Pip,
            NETWORK_TAB => Icon::Add,
            OVERLAY_TAB | APP_TAB => Icon::Settings,
            _ => return,
        };
        let icon_area = RECT {
            left: area.left + px(10),
            right: area.left + px(26),
            ..area
        };
        let ink = if active {
            palette.feature_text
        } else {
            palette.text
        };
        icons::paint(
            dc,
            icons::center(icon_area, px(16)),
            icon,
            if active { ink } else { palette.muted },
            background,
        );
        let label = RECT {
            left: area.left + px(35),
            right: area.right - px(10),
            ..area
        };
        with_ui_font(dc, dpi, 13, if active { 500 } else { 400 }, || {
            paint_text(dc, label, &title, ink, DT_LEFT)
        });
        return;
    }
    if !unsafe { GetDlgItem(owner, PREFERENCE_BACK) }.is_null() {
        let dpi = layout::dpi(owner);
        let area = item.rcItem;
        let dc = item.hDC;
        let id = item.CtlID as i32;
        let (surface, base, ink) = match id {
            PREFERENCE_BACK => (palette.toolbar, palette.toolbar, palette.muted),
            MODE => (palette.background, palette.feature, palette.feature_text),
            IDOK => (palette.toolbar, palette.primary, palette.primary_text),
            IDCANCEL => (palette.toolbar, palette.surface, palette.text),
            _ => (palette.surface, palette.background, palette.text),
        };
        solid_rect(dc, &area, surface);
        if id != PREFERENCE_BACK || swiss() || focused || pressed {
            box_fill(
                dc,
                area,
                base,
                if focused {
                    palette.focus
                } else if id == MODE || id == IDOK {
                    base
                } else {
                    palette.border
                },
                ui_radius(dpi, false),
            );
        }
        if id == PREFERENCE_BACK {
            icons::paint(
                dc,
                icons::center(area, layout::scale(22, dpi)),
                Icon::Back,
                ink,
                base,
            );
        } else {
            let ink = if item.itemState & ODS_DISABLED != 0 {
                palette.muted
            } else {
                ink
            };
            with_ui_font(dc, dpi, 13, 500, || {
                paint_text(dc, area, &title, ink, DT_CENTER)
            });
        }
        return;
    }
    let active_mode = matches!(item.CtlID as i32, WORK_MODE | FULL_MODE)
        && unsafe { GetWindowLongPtrW(item.hwndItem, GWLP_USERDATA) != 0 };
    let primary = active_mode
        || matches!(
            (item.CtlID as i32, title.as_str()),
            (IDOK | MODE, _) | (AUDIO, "Звук вкл.") | (VIEW_ONLY, "Управление") | (PIP, "✓ PiP")
        );
    let disabled = item.itemState & ODS_DISABLED != 0;
    let (background, border) = match (primary, disabled, pressed) {
        (_, true, _) => (palette.surface, palette.border),
        (true, false, true) => (palette.primary_pressed, palette.focus),
        (true, false, false) => (palette.primary, palette.primary),
        (false, false, true) => (palette.selected, palette.focus),
        _ => (palette.surface, palette.border),
    };
    let header = matches!(
        item.CtlID as i32,
        REFRESH
            | ADD
            | SETTINGS
            | QUALITY
            | AUDIO
            | VIEW_ONLY
            | FULLSCREEN
            | MODE
            | PIP
            | WORK_MODE
            | FULL_MODE
    );
    solid_rect(
        item.hDC,
        &item.rcItem,
        if header {
            palette.toolbar
        } else {
            palette.background
        },
    );
    box_fill(
        item.hDC,
        item.rcItem,
        background,
        if focused { palette.focus } else { border },
        corner(8),
    );
    let mut rect = item.rcItem;
    rect.left += 5;
    rect.right -= 5;
    let glyph = match item.CtlID as i32 {
        REFRESH => Some("↻"),
        ADD => Some("+"),
        SETTINGS => Some("⚙"),
        _ => None,
    };
    let color = if disabled {
        palette.muted
    } else if primary {
        palette.primary_text
    } else {
        palette.text
    };
    if let Some(glyph) = glyph {
        with_heading_font(item.hDC, 145, || {
            paint_text(item.hDC, rect, glyph, color, DT_CENTER)
        });
        return;
    }
    let label = || paint_text(item.hDC, rect, &title, color, DT_CENTER);
    if primary {
        with_heading_font(item.hDC, 100, label);
    } else {
        label();
    }
}

fn paint_launcher_button(item: &DRAWITEMSTRUCT, dpi: i32) {
    let id = item.CtlID as i32;
    let area = item.rcItem;
    let dc = item.hDC;
    let px = |value| layout::scale(value, dpi);
    let palette = palette();
    let pressed = item.itemState & ODS_SELECTED != 0;
    let focused = item.itemState & ODS_FOCUS != 0;
    let hovered = item.itemState & ODS_HOTLIGHT != 0;
    let disabled = item.itemState & ODS_DISABLED != 0;
    let active = unsafe { GetWindowLongPtrW(item.hwndItem, GWLP_USERDATA) != 0 };
    let (symbol, show_label) = match id {
        REFRESH => (Icon::Refresh, false),
        ADD | SEARCH_DISCOVER => (Icon::Add, false),
        SETTINGS => (Icon::Settings, false),
        DISPLAY_BACK => (Icon::Back, false),
        GRID_TOGGLE => (Icon::Grid, false),
        LIST_TOGGLE => (Icon::List, false),
        OFFLINE_TOGGLE => (Icon::Eye, true),
        ACCOUNT_SIGN_OUT => (Icon::Back, true),
        UPDATES => (Icon::Update, false),
        WORK_MODE => (Icon::Monitor, true),
        FULL_MODE => (Icon::Gamepad, true),
        VIEW_ONLY => (if active { Icon::Eye } else { Icon::Control }, true),
        FULLSCREEN => (if active { Icon::Expand } else { Icon::Contain }, true),
        PIP => (if active { Icon::Pip } else { Icon::PipOff }, true),
        AUDIO => (if active { Icon::Sound } else { Icon::SoundOff }, true),
        QUALITY => (Icon::Chevron, true),
        _ => return,
    };
    let grid = matches!(
        id,
        GRID_TOGGLE | LIST_TOGGLE | OFFLINE_TOGGLE | ACCOUNT_SIGN_OUT
    );
    let search = id == SEARCH_DISCOVER;
    let root = if grid || search {
        palette.background
    } else {
        palette.toolbar
    };
    let solid_active = active && matches!(id, FULL_MODE | WORK_MODE | GRID_TOGGLE | LIST_TOGGLE);
    let feature = active && matches!(id, AUDIO | VIEW_ONLY | FULLSCREEN | PIP);
    let base = if solid_active {
        if pressed {
            palette.primary_pressed
        } else {
            palette.primary
        }
    } else if feature {
        palette.feature
    } else if pressed || hovered {
        palette.hover
    } else if show_label {
        palette.surface
    } else {
        root
    };
    let border = if focused && !pressed {
        palette.focus
    } else if solid_active {
        base
    } else if feature {
        icons::mix(palette.border, palette.focus, 66)
    } else {
        palette.border
    };
    let ink = if solid_active {
        palette.primary_text
    } else if feature {
        palette.feature_text
    } else if show_label {
        palette.text
    } else {
        palette.muted
    };
    let ink = if disabled {
        icons::mix(base, ink, 120)
    } else {
        ink
    };
    solid_rect(dc, &area, root);
    if focused || show_label || solid_active || pressed || hovered || swiss() {
        box_fill(
            dc,
            area,
            base,
            if !swiss() && !show_label && !focused {
                base
            } else {
                border
            },
            ui_radius(dpi, false),
        );
    }
    if !show_label {
        icons::paint(
            dc,
            icons::center(area, px(if search { 17 } else { 22 })),
            symbol,
            ink,
            base,
        );
        return;
    }
    let title = window_text(item.hwndItem);
    with_ui_font(dc, dpi, 12, if id == QUALITY { 600 } else { 500 }, || {
        let icon_size = px(if id == QUALITY { 14 } else { 17 });
        let gap = px(7);
        let text =
            (text_width(dc, &title) + px(2)).min(area.right - area.left - icon_size - gap - px(16));
        let left = (area.left + area.right - text - icon_size - gap) / 2;
        if id == QUALITY {
            let label = RECT {
                left,
                right: left + text,
                ..area
            };
            paint_text(dc, label, &title, ink, DT_LEFT);
            let icon_area = RECT {
                left: label.right + gap,
                right: label.right + gap + icon_size,
                ..area
            };
            icons::paint(dc, icons::center(icon_area, icon_size), symbol, ink, base);
        } else {
            let icon_area = RECT {
                left,
                right: left + icon_size,
                ..area
            };
            icons::paint(dc, icons::center(icon_area, icon_size), symbol, ink, base);
            let label = RECT {
                left: icon_area.right + gap,
                right: area.right - px(4),
                ..area
            };
            paint_text(dc, label, &title, ink, DT_LEFT);
        }
    });
}

fn window_text(window: HWND) -> String {
    let mut text = [0; 128];
    let length = unsafe { GetWindowTextW(window, text.as_mut_ptr(), text.len() as i32) };
    String::from_utf16_lossy(&text[..length as usize])
}

fn list_text(item: &DRAWITEMSTRUCT, measure: u32, read: u32) -> Option<String> {
    if item.itemID == u32::MAX {
        return None;
    }
    control_item_text(item.hwndItem, item.itemID as usize, measure, read)
}

fn control_item_text(control: HWND, index: usize, measure: u32, read: u32) -> Option<String> {
    let len = unsafe { SendMessageW(control, measure, index, 0) };
    if len < 0 {
        return None;
    }
    let mut text = vec![0_u16; len as usize + 1];
    let len = unsafe { SendMessageW(control, read, index, text.as_mut_ptr() as isize) };
    (len >= 0).then(|| String::from_utf16_lossy(&text[..len as usize]))
}

fn paint_text(hdc: HDC, mut rect: RECT, label: &str, color: u32, flags: u32) {
    let text = wide(label);
    unsafe {
        SetTextColor(hdc, colorref(color));
        DrawTextW(
            hdc,
            text.as_ptr(),
            -1,
            &mut rect,
            flags | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX,
        );
    }
}

fn solid_rect(hdc: HDC, rect: &RECT, color: u32) {
    unsafe {
        SetDCBrushColor(hdc, colorref(color));
        FillRect(hdc, rect, GetStockObject(DC_BRUSH) as HBRUSH);
    }
}

fn box_fill(hdc: HDC, rect: RECT, color: u32, border: u32, radius: i32) {
    unsafe {
        let pen = SelectObject(hdc, GetStockObject(DC_PEN));
        let brush = SelectObject(hdc, GetStockObject(DC_BRUSH));
        SetDCPenColor(hdc, colorref(border));
        SetDCBrushColor(hdc, colorref(color));
        RoundRect(
            hdc,
            rect.left,
            rect.top,
            rect.right,
            rect.bottom,
            radius,
            radius,
        );
        SelectObject(hdc, brush);
        SelectObject(hdc, pen);
    }
}

fn with_heading_font(hdc: HDC, scale: i32, paint: impl FnOnce()) {
    unsafe {
        let mut definition = LOGFONTW::default();
        if GetObjectW(
            GetCurrentObject(hdc, OBJ_FONT as u32),
            size_of::<LOGFONTW>() as i32,
            (&mut definition as *mut LOGFONTW).cast(),
        ) == 0
        {
            paint();
            return;
        }
        definition.lfHeight = definition.lfHeight * scale / 100;
        definition.lfWeight = FW_SEMIBOLD as i32;
        let font = CreateFontIndirectW(&definition);
        if font.is_null() {
            paint();
            return;
        }
        let previous = SelectObject(hdc, font);
        paint();
        SelectObject(hdc, previous);
        DeleteObject(font);
    }
}
