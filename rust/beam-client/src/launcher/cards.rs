use std::{
    cell::{Cell, RefCell},
    ptr,
    time::{Duration, Instant},
};

use windows_sys::Win32::{
    Foundation::{HWND, LPARAM, LRESULT, POINT, RECT, WPARAM},
    Graphics::Gdi::{
        BeginPaint, BitBlt, CreateCompatibleBitmap, CreateCompatibleDC, DeleteDC, DeleteObject,
        EndPaint, HDC, HGDIOBJ, InvalidateRect, MapWindowPoints, PAINTSTRUCT, SRCCOPY,
        ScreenToClient, SelectObject,
    },
    UI::{
        Controls::{SetScrollInfo, ShowScrollBar, WM_MOUSELEAVE},
        Input::KeyboardAndMouse::{
            GetCapture, GetFocus, ReleaseCapture, SetCapture, SetFocus, TME_LEAVE, TRACKMOUSEEVENT,
            TrackMouseEvent, VK_DOWN, VK_END, VK_HOME, VK_LEFT, VK_NEXT, VK_PRIOR, VK_RETURN,
            VK_RIGHT, VK_UP,
        },
        Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass},
        WindowsAndMessaging::*,
    },
};

use super::{HOST, HOST_RIGHT, combo, layout, theme, wide};

pub const COMMAND: u32 = WM_APP + 2;
pub const PRIMARY: isize = 1;
pub const MORE: isize = 2;
const SUBCLASS_ID: usize = 1;
const OFFSET: u32 = WM_APP + 3;
const SET_OFFSET: u32 = WM_APP + 4;
const HOVER_CHANGED: u32 = WM_APP + 5;
const HOVER_ALPHA: u32 = WM_APP + 6;
const SCROLL_TIMER: usize = 6;
const HOVER_TIMER: usize = 7;
const SCROLL_DURATION: Duration = Duration::from_millis(170);
const HOVER_DURATION: Duration = Duration::from_millis(105);
const WHEEL_PAGESCROLL: u32 = u32::MAX;

#[derive(Clone, Copy, Eq, PartialEq)]
pub struct Card {
    pub control: i32,
    pub row: usize,
}

impl Card {
    pub fn in_projection(index: usize, grid: bool) -> Self {
        Self {
            control: if grid && index % 2 != 0 {
                HOST_RIGHT
            } else {
                HOST
            },
            row: if grid { index / 2 } else { index },
        }
    }

    pub fn from_command(value: WPARAM) -> Self {
        Self {
            control: (value >> 16) as i32,
            row: value & 0xffff,
        }
    }

    pub fn host_index(self, window: HWND) -> Option<usize> {
        usize::try_from(combo(window, self.control, LB_GETITEMDATA, self.row, 0)).ok()
    }

    pub fn select(self, window: HWND, focus: bool) {
        let other = if self.control == HOST {
            HOST_RIGHT
        } else {
            HOST
        };
        combo(window, other, LB_SETCURSEL, usize::MAX, 0);
        combo(window, self.control, LB_SETCURSEL, self.row, 0);
        let list = unsafe { GetDlgItem(window, self.control) };
        if focus {
            unsafe { SetFocus(list) };
        }
        sync_scroll(list);
    }
}

pub fn selected_in(window: HWND, control: i32) -> Option<Card> {
    let row = usize::try_from(combo(window, control, LB_GETCURSEL, 0, 0)).ok()?;
    let card = Card { control, row };
    card.host_index(window).map(|_| card).or_else(|| {
        // The right column has an empty last row if the host count is odd.
        let fallback = Card { control: HOST, row };
        fallback.host_index(window).map(|_| fallback)
    })
}

pub fn selected(window: HWND) -> Option<Card> {
    selected_in(window, HOST).or_else(|| selected_in(window, HOST_RIGHT))
}

pub fn change_columns(window: HWND, grid: bool) {
    let right = unsafe { GetDlgItem(window, HOST_RIGHT) };
    unsafe {
        let right_visible = GetWindowLongW(right, GWL_STYLE) as u32 & WS_VISIBLE != 0;
        if right_visible != grid {
            ShowWindow(right, if grid { SW_SHOWNA } else { SW_HIDE });
        }
    }
}

pub fn update_scrollbars(window: HWND, grid: bool) {
    for id in [HOST, HOST_RIGHT] {
        let list = unsafe { GetDlgItem(window, id) };
        let enabled = id == if grid { HOST_RIGHT } else { HOST };
        let (content, page, _) = viewport_size(list);
        let visible = unsafe { GetWindowLongW(list, GWL_STYLE) } as u32 & WS_VSCROLL != 0;
        let show = enabled && content > page;
        if visible != show {
            unsafe { ShowScrollBar(list, SB_VERT, i32::from(show)) };
        }
        restore_scroll(list, offset(list));
    }
}

pub fn clear(window: HWND) {
    for id in [HOST, HOST_RIGHT] {
        set_hover(unsafe { GetDlgItem(window, id) }, None);
        combo(window, id, WM_CANCELMODE, 0, 0);
        combo(window, id, LB_RESETCONTENT, 0, 0);
    }
}

pub fn repaint(window: HWND) {
    for id in [HOST, HOST_RIGHT] {
        unsafe { InvalidateRect(GetDlgItem(window, id), ptr::null(), 0) };
    }
}

pub fn append(window: HWND, control: i32, label: &str, index: Option<usize>) -> Option<Card> {
    let text = wide(label);
    let row = usize::try_from(combo(
        window,
        control,
        LB_ADDSTRING,
        0,
        text.as_ptr() as isize,
    ))
    .ok()?;
    combo(
        window,
        control,
        LB_SETITEMDATA,
        row,
        index.map_or(-1, |index| index as isize),
    );
    Some(Card { control, row })
}

pub fn focused(window: HWND) -> bool {
    let focus = unsafe { GetFocus() };
    focus == unsafe { GetDlgItem(window, HOST) }
        || focus == unsafe { GetDlgItem(window, HOST_RIGHT) }
}

pub fn tiled(owner: HWND) -> bool {
    unsafe { GetWindowLongW(GetDlgItem(owner, HOST_RIGHT), GWL_STYLE) as u32 & WS_VISIBLE != 0 }
}

pub struct Geometry {
    pub card: RECT,
    pub preview: RECT,
    pub action: RECT,
    pub more: RECT,
}

impl Geometry {
    pub fn new(list: HWND, row: RECT) -> Self {
        let owner = unsafe { GetParent(list) };
        let dpi = layout::dpi(owner);
        let px = |value| layout::scale(value, dpi);
        let swiss = theme::swiss();
        let tile = tiled(owner);
        let card = if tile {
            RECT {
                left: row.left + px(6),
                top: row.top + px(6),
                right: row.right - px(6),
                bottom: row.bottom - px(6),
            }
        } else {
            RECT {
                bottom: row.bottom - px(if swiss { 8 } else { 12 }),
                right: row.right - px(1),
                ..row
            }
        };
        let h = card.bottom - card.top;
        let button_h = px(if swiss { 38 } else { 34 });
        let button_y = if tile {
            card.bottom - button_h - px(18)
        } else {
            card.top + (h - button_h) / 2
        };
        let more = RECT {
            left: card.right - px(40),
            right: card.right - px(6),
            top: button_y - (px(38) - button_h) / 2,
            bottom: button_y + (px(38) + button_h) / 2,
        };
        let action = RECT {
            left: if tile {
                card.left + px(18)
            } else {
                card.right - px(174)
            },
            right: card.right - px(48),
            top: button_y,
            bottom: button_y + button_h,
        };
        let preview_h = px(if tile { 68 } else { 90 });
        let preview_x = card.left + px(if swiss { 18 } else { 14 });
        let preview_y = if tile {
            card.top + px(62)
        } else {
            card.top + (h - preview_h) / 2
        };
        let preview_w = px(if tile {
            96
        } else if card.right - card.left < px(700) {
            108
        } else {
            152
        });
        let preview = RECT {
            left: preview_x,
            top: preview_y,
            right: preview_x + preview_w,
            bottom: preview_y + preview_h,
        };
        Self {
            card,
            preview,
            action,
            more,
        }
    }
}

pub fn hover_alpha(list: HWND, row: u32) -> u32 {
    if unsafe { GetWindowLongPtrW(list, GWLP_USERDATA) } != row as isize + 1 {
        return 0;
    }
    unsafe { SendMessageW(list, HOVER_ALPHA, 0, 0) as u32 }
}

fn set_hover(list: HWND, row: Option<usize>) {
    let next = row.map_or(0, |row| row as isize + 1);
    let old = unsafe { SetWindowLongPtrW(list, GWLP_USERDATA, next) };
    if old == next {
        return;
    }
    unsafe { SendMessageW(list, HOVER_CHANGED, usize::from(next > 0), 0) };
    for key in [old, next] {
        if key > 0
            && let Some(rect) = row_rect(list, key as usize - 1)
        {
            unsafe { InvalidateRect(list, &rect, 0) };
        }
    }
}

#[derive(Default)]
struct Viewport {
    offset: Cell<i32>,
    pressed: Cell<usize>,
    motion: Cell<Option<Motion>>,
    wheel_fraction: Cell<i32>,
    hover_started: Cell<Option<Instant>>,
    surface: RefCell<Option<Surface>>,
}

#[derive(Clone, Copy)]
struct Motion {
    from: i32,
    to: i32,
    started: Instant,
}

impl Motion {
    fn position(self, now: Instant) -> (i32, bool) {
        let elapsed = now.saturating_duration_since(self.started);
        let t = (elapsed.as_secs_f64() / SCROLL_DURATION.as_secs_f64()).min(1.0);
        let progress = 1.0 - (1.0 - t).powi(3);
        (
            self.from + (f64::from(self.to - self.from) * progress).round() as i32,
            t == 1.0,
        )
    }
}

struct Surface {
    dc: HDC,
    bitmap: HGDIOBJ,
    previous: HGDIOBJ,
    size: (i32, i32),
}

impl Surface {
    fn new(target: HDC, size: (i32, i32)) -> Option<Self> {
        let dc = unsafe { CreateCompatibleDC(target) };
        if dc.is_null() {
            return None;
        }
        let bitmap = unsafe { CreateCompatibleBitmap(target, size.0, size.1) };
        if bitmap.is_null() {
            unsafe { DeleteDC(dc) };
            return None;
        }
        let previous = unsafe { SelectObject(dc, bitmap) };
        Some(Self {
            dc,
            bitmap,
            previous,
            size,
        })
    }
}

impl Drop for Surface {
    fn drop(&mut self) {
        unsafe {
            SelectObject(self.dc, self.previous);
            DeleteObject(self.bitmap);
            DeleteDC(self.dc);
        }
    }
}

pub fn install(window: HWND) {
    let state = Box::into_raw(Box::new(Viewport::default()));
    if unsafe { SetWindowSubclass(window, Some(list_proc), SUBCLASS_ID, state as usize) } == 0 {
        unsafe { drop(Box::from_raw(state)) };
    }
}

fn viewport_size(list: HWND) -> (i32, i32, i32) {
    let mut client = RECT::default();
    let height = theme::host_height(unsafe { GetParent(list) });
    let count = unsafe {
        GetClientRect(list, &mut client);
        SendMessageW(list, LB_GETCOUNT, 0, 0).clamp(0, i32::MAX as isize) as i32
    };
    (count.saturating_mul(height), client.bottom.max(1), height)
}

fn set_offset(list: HWND, state: &Viewport, next: i32) {
    let (content, page, _) = viewport_size(list);
    let next = next.clamp(0, (content - page).max(0));
    let scroll = SCROLLINFO {
        cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
        fMask: SIF_RANGE | SIF_PAGE | SIF_POS,
        nMin: 0,
        nMax: (content - 1).max(0),
        nPage: page as u32,
        nPos: next,
        ..Default::default()
    };
    let visible = unsafe { GetWindowLongW(list, GWL_STYLE) } as u32 & WS_VSCROLL != 0;
    if visible {
        unsafe { SetScrollInfo(list, SB_VERT, &scroll, 1) };
    }
    if state.offset.replace(next) != next {
        set_hover(list, None);
        unsafe { InvalidateRect(list, ptr::null(), 0) };
    }
}

pub fn offset(list: HWND) -> i32 {
    unsafe { SendMessageW(list, OFFSET, 0, 0) as i32 }
}

pub fn restore_scroll(list: HWND, offset: i32) {
    unsafe { SendMessageW(list, SET_OFFSET, offset.max(0) as usize, 0) };
}

fn stop_scroll(list: HWND, state: &Viewport) {
    if state.motion.replace(None).is_some() {
        unsafe { KillTimer(list, SCROLL_TIMER) };
    }
}

fn animate_scroll(list: HWND, state: &Viewport, next: i32) {
    let (content, page, _) = viewport_size(list);
    let next = next.clamp(0, (content - page).max(0));
    if next == state.offset.get() {
        stop_scroll(list, state);
        return;
    }
    if animations_enabled()
        && (state.motion.get().is_some() || unsafe { SetTimer(list, SCROLL_TIMER, 15, None) } != 0)
    {
        state.motion.set(Some(Motion {
            from: state.offset.get(),
            to: next,
            started: Instant::now(),
        }));
    } else {
        stop_scroll(list, state);
        set_offset(list, state, next);
        sync_scroll(list);
    }
}

fn animations_enabled() -> bool {
    let mut enabled = 0i32;
    unsafe {
        SystemParametersInfoW(
            SPI_GETCLIENTAREAANIMATION,
            0,
            (&mut enabled as *mut i32).cast(),
            0,
        ) != 0
            && enabled != 0
    }
}

fn ensure_visible(list: HWND, state: &Viewport, row: usize) {
    let (_, page, height) = viewport_size(list);
    let start = (row as i32).saturating_mul(height);
    let offset = state
        .offset
        .get()
        .clamp((start + height - page).clamp(0, start), start);
    stop_scroll(list, state);
    set_offset(list, state, offset);
}

fn select_row(list: HWND, row: usize) {
    unsafe {
        let before = SendMessageW(list, LB_GETCURSEL, 0, 0);
        SetFocus(list);
        SendMessageW(list, LB_SETCURSEL, row, 0);
        if before != row as isize {
            let command = GetDlgCtrlID(list) as usize | ((LBN_SELCHANGE as usize) << 16);
            SendMessageW(GetParent(list), WM_COMMAND, command, list as LPARAM);
        }
    }
}

pub fn menu_anchor(list: HWND, row: usize) -> Option<RECT> {
    let mut rect = Geometry::new(list, row_rect(list, row)?).more;
    unsafe { MapWindowPoints(list, ptr::null_mut(), (&mut rect as *mut RECT).cast(), 2) };
    Some(rect)
}

fn row_rect(list: HWND, row: usize) -> Option<RECT> {
    let mut rect = RECT::default();
    let status =
        unsafe { SendMessageW(list, LB_GETITEMRECT, row, (&mut rect as *mut RECT) as isize) };
    (status != LB_ERR as isize).then_some(rect)
}

fn unpack(value: LPARAM) -> POINT {
    POINT {
        x: value as i16 as i32,
        y: (value >> 16) as i16 as i32,
    }
}

fn inside(point: POINT, rect: RECT) -> bool {
    (rect.left..rect.right).contains(&point.x) && (rect.top..rect.bottom).contains(&point.y)
}

fn row_at(list: HWND, point: POINT) -> Option<(usize, Geometry)> {
    let mut client = RECT::default();
    if unsafe { GetClientRect(list, &mut client) } == 0 || !inside(point, client) {
        return None;
    }
    let height = theme::host_height(unsafe { GetParent(list) });
    let row = (offset(list).saturating_add(point.y) / height) as usize;
    let geometry = Geometry::new(list, row_rect(list, row)?);
    inside(point, geometry.card).then_some((row, geometry))
}

fn button_at(list: HWND, point: POINT) -> Option<(usize, isize)> {
    let (row, geometry) = row_at(list, point)?;
    geometry.button_at(point).map(|action| (row, action))
}

impl Geometry {
    fn button_at(&self, point: POINT) -> Option<isize> {
        if inside(point, self.more) {
            Some(MORE)
        } else if inside(point, self.action) {
            Some(PRIMARY)
        } else {
            None
        }
    }
}

fn grid_sibling(list: HWND) -> Option<HWND> {
    let owner = unsafe { GetParent(list) };
    let right = unsafe { GetDlgItem(owner, HOST_RIGHT) };
    (unsafe { IsWindowVisible(right) } != 0).then(|| {
        if list == right {
            unsafe { GetDlgItem(owner, HOST) }
        } else {
            right
        }
    })
}

pub fn sync_scroll(list: HWND) {
    if let Some(other) = grid_sibling(list) {
        let next = offset(list);
        if offset(other) != next {
            restore_scroll(other, next);
        }
    }
}

fn send_action(list: HWND, row: usize, action: LPARAM) {
    unsafe {
        let value = ((GetDlgCtrlID(list) as usize) << 16) | row;
        SendMessageW(GetParent(list), COMMAND, value, action);
    }
}

unsafe extern "system" fn list_proc(
    window: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    _: usize,
    data: usize,
) -> LRESULT {
    let state = unsafe { &*(data as *const Viewport) };
    match message {
        WM_PAINT => unsafe {
            let mut paint = PAINTSTRUCT::default();
            let dc = BeginPaint(window, &mut paint);
            let mut bounds = RECT::default();
            GetClientRect(window, &mut bounds);
            let size = (bounds.right, bounds.bottom);
            if size.0 > 0 && size.1 > 0 {
                let mut surface = state.surface.borrow_mut();
                if surface.as_ref().is_none_or(|value| value.size != size) {
                    *surface = Surface::new(dc, size);
                }
                if let Some(surface) = surface.as_ref() {
                    theme::paint_card_list(window, surface.dc);
                    let rect = paint.rcPaint;
                    BitBlt(
                        dc,
                        rect.left,
                        rect.top,
                        rect.right - rect.left,
                        rect.bottom - rect.top,
                        surface.dc,
                        rect.left,
                        rect.top,
                        SRCCOPY,
                    );
                } else {
                    theme::paint_card_list(window, dc);
                }
            }
            EndPaint(window, &paint);
            return 0;
        },
        WM_PRINTCLIENT => {
            theme::paint_card_list(window, wparam as HDC);
            return 0;
        }
        WM_ERASEBKGND => return 1,
        LB_GETITEMHEIGHT => return theme::host_height(unsafe { GetParent(window) }) as isize,
        OFFSET => return state.offset.get() as isize,
        HOVER_CHANGED => {
            if wparam != 0
                && animations_enabled()
                && unsafe { SetTimer(window, HOVER_TIMER, 15, None) } != 0
            {
                state.hover_started.set(Some(Instant::now()));
            } else {
                state.hover_started.set(None);
                unsafe { KillTimer(window, HOVER_TIMER) };
            }
            return 0;
        }
        HOVER_ALPHA => {
            return state.hover_started.get().map_or(255, |started| {
                (255 * started.elapsed().as_millis() / HOVER_DURATION.as_millis()).min(255) as isize
            });
        }
        LB_GETTOPINDEX => return (state.offset.get() / viewport_size(window).2) as isize,
        SET_OFFSET | LB_SETTOPINDEX => {
            stop_scroll(window, state);
            let next = wparam.min(i32::MAX as usize) as i32;
            set_offset(
                window,
                state,
                if message == SET_OFFSET {
                    next
                } else {
                    next.saturating_mul(viewport_size(window).2)
                },
            );
            return 0;
        }
        LB_GETITEMRECT => {
            let count = unsafe { SendMessageW(window, LB_GETCOUNT, 0, 0).max(0) as usize };
            if wparam >= count || lparam == 0 {
                return LB_ERR as isize;
            }
            let height = theme::host_height(unsafe { GetParent(window) });
            let rect = unsafe { &mut *(lparam as *mut RECT) };
            unsafe { GetClientRect(window, rect) };
            rect.top = (wparam as i32).saturating_mul(height) - state.offset.get();
            rect.bottom = rect.top + height;
            return 0;
        }
        LB_SETCURSEL => {
            let result = unsafe { DefSubclassProc(window, message, wparam, lparam) };
            if result >= 0 {
                ensure_visible(window, state, result as usize);
            }
            unsafe { InvalidateRect(window, ptr::null(), 0) };
            return result;
        }
        LB_RESETCONTENT => {
            stop_scroll(window, state);
            state.offset.set(0);
            state.pressed.set(0);
        }
        WM_MOUSEMOVE => {
            let row = row_at(window, unpack(lparam)).and_then(|(row, _)| {
                (unsafe { SendMessageW(window, LB_GETITEMDATA, row, 0) } != LB_ERR as isize)
                    .then_some(row)
            });
            set_hover(window, row);
            let mut tracking = TRACKMOUSEEVENT {
                cbSize: std::mem::size_of::<TRACKMOUSEEVENT>() as u32,
                dwFlags: TME_LEAVE,
                hwndTrack: window,
                dwHoverTime: 0,
            };
            unsafe { TrackMouseEvent(&mut tracking) };
        }
        WM_MOUSELEAVE => set_hover(window, None),
        WM_LBUTTONDOWN | WM_LBUTTONDBLCLK => {
            stop_scroll(window, state);
            if let Some(other) = grid_sibling(window) {
                restore_scroll(other, state.offset.get());
            }
            if let Some((row, geometry)) = row_at(window, unpack(lparam))
                && unsafe { SendMessageW(window, LB_GETITEMDATA, row, 0) } != LB_ERR as isize
            {
                if let Some(action) = geometry.button_at(unpack(lparam)) {
                    state.pressed.set(((row + 1) << 2) | action as usize);
                    unsafe {
                        SetFocus(window);
                        SetCapture(window);
                    }
                } else if message == WM_LBUTTONDBLCLK {
                    send_action(window, row, PRIMARY);
                } else {
                    select_row(window, row);
                }
            }
            return 0;
        }
        WM_LBUTTONUP => {
            let pressed = state.pressed.replace(0);
            if pressed != 0 {
                unsafe {
                    if GetCapture() == window {
                        ReleaseCapture();
                    }
                }
                if let Some((row, action)) = button_at(window, unpack(lparam))
                    && pressed == (((row + 1) << 2) | action as usize)
                {
                    send_action(window, row, action);
                }
            }
            return 0;
        }
        WM_CANCELMODE | WM_CAPTURECHANGED => {
            state.pressed.set(0);
            if message == WM_CANCELMODE && unsafe { GetCapture() == window } {
                unsafe { ReleaseCapture() };
            }
        }
        WM_CONTEXTMENU => {
            let row = if lparam == -1 {
                usize::try_from(unsafe { SendMessageW(window, LB_GETCURSEL, 0, 0) }).ok()
            } else {
                let mut point = unpack(lparam);
                unsafe { ScreenToClient(window, &mut point) };
                row_at(window, point).map(|(row, _)| row)
            };
            if let Some(row) = row {
                send_action(window, row, MORE);
                return 0;
            }
        }
        WM_MOUSEWHEEL => {
            if unsafe { GetDlgCtrlID(window) } == HOST
                && let Some(right) = grid_sibling(window)
            {
                return unsafe { SendMessageW(right, message, wparam, lparam) };
            }
            let (_, page, height) = viewport_size(window);
            let mut lines = 3u32;
            unsafe {
                SystemParametersInfoW(
                    SPI_GETWHEELSCROLLLINES,
                    0,
                    (&mut lines as *mut u32).cast(),
                    0,
                )
            };
            let step = if lines == WHEEL_PAGESCROLL {
                page
            } else {
                (height * lines.min(24) as i32 / 3).min(page)
            };
            let delta = state.wheel_fraction.get() + ((wparam >> 16) as i16 as i32) * step;
            state.wheel_fraction.set(delta % 120);
            let target = state
                .motion
                .get()
                .map_or(state.offset.get(), |motion| motion.to);
            animate_scroll(window, state, target.saturating_sub(delta / 120));
            return 0;
        }
        WM_TIMER if wparam == SCROLL_TIMER => {
            if let Some(motion) = state.motion.get() {
                let (next, done) = motion.position(Instant::now());
                set_offset(window, state, next);
                sync_scroll(window);
                if done {
                    stop_scroll(window, state);
                }
            }
            return 0;
        }
        WM_TIMER if wparam == HOVER_TIMER => {
            let hovered = unsafe { GetWindowLongPtrW(window, GWLP_USERDATA) };
            if hovered > 0
                && let Some(rect) = row_rect(window, hovered as usize - 1)
            {
                unsafe { InvalidateRect(window, &rect, 0) };
            }
            if state
                .hover_started
                .get()
                .is_none_or(|started| started.elapsed() >= HOVER_DURATION)
            {
                state.hover_started.set(None);
                unsafe { KillTimer(window, HOVER_TIMER) };
            }
            return 0;
        }
        WM_VSCROLL => {
            let (content, page, height) = viewport_size(window);
            let top = state
                .motion
                .get()
                .map_or(state.offset.get(), |motion| motion.to);
            let target = match wparam as u16 as i32 {
                SB_LINEUP => top.saturating_sub(height / 3),
                SB_LINEDOWN => top.saturating_add(height / 3),
                SB_PAGEUP => top.saturating_sub(page),
                SB_PAGEDOWN => top.saturating_add(page),
                SB_TOP => 0,
                SB_BOTTOM => content,
                SB_THUMBTRACK | SB_THUMBPOSITION => {
                    let mut info = SCROLLINFO {
                        cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
                        fMask: SIF_TRACKPOS,
                        ..Default::default()
                    };
                    unsafe { GetScrollInfo(window, SB_VERT, &mut info) };
                    stop_scroll(window, state);
                    set_offset(window, state, info.nTrackPos);
                    sync_scroll(window);
                    return 0;
                }
                _ => return 0,
            };
            animate_scroll(window, state, target);
            return 0;
        }
        WM_GETDLGCODE if wparam as u16 == VK_RETURN => return DLGC_WANTMESSAGE as isize,
        WM_KEYDOWN => {
            let key = wparam as u16;
            let selected = unsafe { SendMessageW(window, LB_GETCURSEL, 0, 0) };
            let row = selected.max(0) as usize;
            if key == VK_RETURN && selected >= 0 {
                send_action(window, row, PRIMARY);
                return 0;
            }
            let id = unsafe { GetDlgCtrlID(window) };
            if ((id == HOST && key == VK_RIGHT) || (id == HOST_RIGHT && key == VK_LEFT))
                && let Some(other) = grid_sibling(window)
                && unsafe { SendMessageW(other, LB_GETITEMDATA, row, 0) } != LB_ERR as isize
            {
                select_row(other, row);
                return 0;
            }
            let (content, page, height) = viewport_size(window);
            let count = (content / height) as usize;
            let page = (page / height).max(1) as usize;
            let next = match key {
                VK_UP => row.saturating_sub(1),
                VK_DOWN => row.saturating_add(1),
                VK_PRIOR => row.saturating_sub(page),
                VK_NEXT => row.saturating_add(page),
                VK_HOME => 0,
                VK_END => count.saturating_sub(1),
                _ => return unsafe { DefSubclassProc(window, message, wparam, lparam) },
            };
            let next = next.min(count.saturating_sub(1));
            if unsafe { SendMessageW(window, LB_GETITEMDATA, next, 0) } != LB_ERR as isize {
                select_row(window, next);
            }
            return 0;
        }
        WM_SETFOCUS | WM_KILLFOCUS => unsafe {
            InvalidateRect(window, ptr::null(), 0);
        },
        WM_NCDESTROY => unsafe {
            KillTimer(window, SCROLL_TIMER);
            KillTimer(window, HOVER_TIMER);
            RemoveWindowSubclass(window, Some(list_proc), SUBCLASS_ID);
            drop(Box::from_raw(data as *mut Viewport));
        },
        _ => {}
    }
    unsafe { DefSubclassProc(window, message, wparam, lparam) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn smooth_scroll_visits_intermediate_offsets_and_settles() {
        let started = Instant::now();
        let motion = Motion {
            from: 580,
            to: 100,
            started,
        };
        assert_eq!(motion.position(started), (580, false));
        let (middle, done) = motion.position(started + Duration::from_millis(32));
        assert!((101..580).contains(&middle) && !done);
        assert_eq!(motion.position(started + SCROLL_DURATION), (100, true));
    }

    #[test]
    fn visual_order_remains_row_major_in_the_second_column() {
        let grid: Vec<_> = (0..5)
            .map(|slot| Card::in_projection(slot, true))
            .map(|card| (card.control, card.row))
            .collect();
        assert_eq!(
            grid,
            [
                (HOST, 0),
                (HOST_RIGHT, 0),
                (HOST, 1),
                (HOST_RIGHT, 1),
                (HOST, 2)
            ]
        );
        assert_eq!(Card::in_projection(3, false).control, HOST);
        assert_eq!(Card::in_projection(3, false).row, 3);
    }
}
