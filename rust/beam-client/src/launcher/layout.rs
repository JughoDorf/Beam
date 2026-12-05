use std::ptr;

use windows_sys::Win32::{
    Foundation::{HWND, LPARAM, RECT, WPARAM},
    Graphics::Gdi::{RDW_ALLCHILDREN, RDW_ERASE, RDW_INVALIDATE, RedrawWindow},
    System::LibraryLoader::{GetModuleHandleW, GetProcAddress},
    UI::{HiDpi::GetDpiForWindow, WindowsAndMessaging::*},
};

use super::{
    ACCOUNT_SIGN_OUT, ADD, AUDIO, COMPUTERS_LABEL, FOOTER, FULL_MODE, FULLSCREEN, GRID_TOGGLE,
    HOST, HOST_RIGHT, LIST_TOGGLE, MAIN_ITEMS, OFFLINE_TOGGLE, PIP, QUALITY, REFRESH, SEARCH,
    SEARCH_DISCOVER, SEARCH_LABEL, SETTINGS, STATUS, TITLE, VIEW_ONLY, WORK_MODE, theme, wide,
};

const MIN_WIDTH: i32 = 640;
const MIN_HEIGHT: i32 = 480;
const GRID_MIN_WIDTH: i32 = 840;
pub const REFLOW: u32 = WM_APP + 1;

type SetDpiContext = unsafe extern "system" fn(isize) -> isize;

pub struct DpiContext(Option<(SetDpiContext, isize)>);

impl DpiContext {
    pub fn for_launcher() -> Self {
        let previous = unsafe {
            let user32 = GetModuleHandleW(wide("user32.dll").as_ptr());
            GetProcAddress(user32, c"SetThreadDpiAwarenessContext".as_ptr().cast()).and_then(
                |proc| {
                    let set = std::mem::transmute::<_, SetDpiContext>(proc);
                    const PER_MONITOR_V2: isize = -4;
                    let previous = set(PER_MONITOR_V2);
                    (previous != 0).then_some((set, previous))
                },
            )
        };
        Self(previous)
    }
}

impl Drop for DpiContext {
    fn drop(&mut self) {
        if let Some((set, previous)) = self.0 {
            unsafe { set(previous) };
        }
    }
}

pub fn dpi(window: HWND) -> i32 {
    let value = unsafe { GetDpiForWindow(window) } as i32;
    if value > 0 { value } else { 96 }
}

pub fn scale(value: i32, dpi: i32) -> i32 {
    value * dpi / 96
}

fn logical(value: i32, dpi: i32) -> i32 {
    (value * 96 + dpi / 2) / dpi
}

pub fn logical_width(window: HWND) -> i32 {
    let mut area = RECT::default();
    unsafe { GetClientRect(window, &mut area) };
    logical(area.right, dpi(window))
}

pub fn initial_size(window: HWND) {
    unsafe {
        let (mut client, mut frame) = (RECT::default(), RECT::default());
        GetClientRect(window, &mut client);
        GetWindowRect(window, &mut frame);
        let width = scale(900, dpi(window)) + frame.right - frame.left - client.right;
        let height = scale(600, dpi(window)) + frame.bottom - frame.top - client.bottom;
        SetWindowPos(
            window,
            ptr::null_mut(),
            (frame.left + frame.right - width) / 2,
            (frame.top + frame.bottom - height) / 2,
            width,
            height,
            SWP_NOACTIVATE | SWP_NOZORDER,
        );
    }
}

fn placement(
    id: i32,
    width: i32,
    height: i32,
    swiss: bool,
    grid: bool,
    status: bool,
) -> Option<[i32; 4]> {
    let nav = if swiss { 64 } else { 58 };
    let (modes, header) = mode_positions(width, nav);
    if let Some((_, rect)) = modes.iter().find(|(control, _)| *control == id) {
        return Some(*rect);
    }
    let right_controls = width - 138;
    let title_w = if swiss && width >= 1000 { 204 } else { 112 };
    let search_left = 12 + if title_w == 204 { 204 } else { 96 } + 12;
    let search_width = (right_controls - search_left - 12).min(340);
    let search_x = (search_left + right_controls - search_width) / 2;
    let search_y = (nav - 34) / 2;
    let footer = if swiss { 30 } else { 0 };
    let heading = if swiss { 76 } else { 64 };
    let margin = if swiss {
        20
    } else {
        16.max((width - 1200) / 2)
    };
    let hosts_w = width - 2 * margin;
    let hosts_y = header + heading;
    let hosts_end = height - footer - if status { 30 } else { 8 };
    let row_width = if grid { hosts_w / 2 } else { hosts_w };
    let filter_x = width - if swiss { 260 } else { 170 + margin };
    let result = match id {
        TITLE => [12, 0, title_w, nav],
        REFRESH => [width - 138, (nav - 38) / 2, 38, 38],
        ADD => [width - 94, (nav - 38) / 2, 38, 38],
        SETTINGS => [width - 50, (nav - 38) / 2, 38, 38],
        SEARCH_LABEL => [search_x + 8, search_y + 8, 18, 18],
        SEARCH => [search_x + 32, search_y + 9, search_width - 68, 18],
        SEARCH_DISCOVER => [search_x + search_width - 33, search_y + 1, 32, 32],
        COMPUTERS_LABEL => [margin, header, filter_x - margin - 112, heading],
        GRID_TOGGLE if swiss => [width - 96, header + (heading - 36) / 2, 36, 36],
        LIST_TOGGLE if swiss => [width - 54, header + (heading - 36) / 2, 36, 36],
        OFFLINE_TOGGLE => [filter_x, header + (heading - 34) / 2, 152, 34],
        ACCOUNT_SIGN_OUT => [filter_x - 104, header + (heading - 34) / 2, 96, 34],
        HOST => [margin, hosts_y, row_width, hosts_end - hosts_y],
        HOST_RIGHT if grid => [
            margin + row_width,
            hosts_y,
            hosts_w - row_width,
            hosts_end - hosts_y,
        ],
        STATUS if status => [margin, hosts_end, hosts_w, 28],
        FOOTER if swiss => [0, height - footer, width, footer],
        _ => return None,
    };
    Some(result)
}

const MODE_COUNT: usize = 7;

fn mode_positions(width: i32, nav: i32) -> ([(i32, [i32; 4]); MODE_COUNT], i32) {
    let narrow = width < 760;
    let mut x = 12;
    let mut y = nav;
    let mut parts = [
        (FULL_MODE, 128),
        (WORK_MODE, 92),
        (VIEW_ONLY, if narrow { 106 } else { 142 }),
        (FULLSCREEN, 126),
        (PIP, 95),
        (AUDIO, 69),
        (QUALITY, 165),
    ]
    .map(|(id, w)| (id, [0, 0, w, 34]));
    for (id, rect) in &mut parts {
        if x + rect[2] > width - 12 {
            x = 12;
            y += 40;
        }
        rect[0] = x;
        rect[1] = y;
        x += rect[2]
            + match *id {
                FULL_MODE => 2,
                WORK_MODE => 21,
                _ => 6,
            };
    }
    (parts, y + 34 + 12)
}

fn pixels([x, y, w, h]: [i32; 4], dpi: i32) -> RECT {
    RECT {
        left: scale(x, dpi),
        top: scale(y, dpi),
        right: scale(x + w, dpi),
        bottom: scale(y + h, dpi),
    }
}

pub fn header_height(window: HWND, client_width: i32) -> i32 {
    let dpi = dpi(window);
    let nav = if theme::swiss() { 64 } else { 58 };
    scale(mode_positions(logical(client_width, dpi), nav).1, dpi)
}

pub fn grid_fits(window: HWND) -> bool {
    logical_width(window) >= GRID_MIN_WIDTH
}

pub fn handle(window: HWND, message: u32, wparam: WPARAM, lparam: LPARAM, grid: bool) -> isize {
    unsafe {
        let mut area = RECT::default();
        GetClientRect(window, &mut area);
        if message == WM_GETMINMAXINFO {
            let Some(limits) = (lparam as *mut MINMAXINFO).as_mut() else {
                return 0;
            };
            let dpi = dpi(window);
            let mut frame = RECT::default();
            GetWindowRect(window, &mut frame);
            limits.ptMinTrackSize.x =
                scale(MIN_WIDTH, dpi) + (frame.right - frame.left - area.right).max(0);
            limits.ptMinTrackSize.y =
                scale(MIN_HEIGHT, dpi) + (frame.bottom - frame.top - area.bottom).max(0);
            return 1;
        }
        if wparam == SIZE_MINIMIZED as usize || area.right <= 0 || area.bottom <= 0 {
            return 0;
        }
        let dpi = dpi(window);
        let width = logical(area.right, dpi);
        let height = logical(area.bottom, dpi);
        let status = GetWindowLongW(GetDlgItem(window, STATUS), GWL_STYLE) as u32 & WS_VISIBLE != 0;
        let items = MAIN_ITEMS.iter().filter_map(|item| {
            let rect = placement(item.id, width, height, theme::swiss(), grid, status)?;
            Some((GetDlgItem(window, item.id), pixels(rect, dpi)))
        });
        let mut batch = BeginDeferWindowPos(MAIN_ITEMS.len() as i32);
        for (control, rect) in items.clone() {
            if batch.is_null() {
                break;
            }
            batch = DeferWindowPos(
                batch,
                control,
                ptr::null_mut(),
                rect.left,
                rect.top,
                rect.right - rect.left,
                (rect.bottom - rect.top).max(1),
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW,
            );
        }
        if batch.is_null() || EndDeferWindowPos(batch) == 0 {
            for (control, rect) in items {
                MoveWindow(
                    control,
                    rect.left,
                    rect.top,
                    rect.right - rect.left,
                    (rect.bottom - rect.top).max(1),
                    0,
                );
            }
        }
        RedrawWindow(
            window,
            ptr::null(),
            ptr::null_mut(),
            RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN,
        );
    }
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::launcher::{PREFERENCE_PAGES, preference_items, settings_view::PageLayout};

    #[test]
    fn settings_sections_fit_beside_navigation_and_above_footer() {
        let items = preference_items();
        for width in [640, 799, 800, 900, 1280] {
            for height in [480, 600] {
                for swiss in [false, true] {
                    let metrics = PageLayout::new(width, height, swiss);
                    for page in &PREFERENCE_PAGES {
                        let [x, y, w, h] = metrics.card(page.id);
                        assert!(x + w <= width && y + h <= metrics.footer, "{}", page.title);
                        let mut placed = Vec::new();
                        for item in &items {
                            if !page.controls.contains(&item.id)
                                && PREFERENCE_PAGES
                                    .iter()
                                    .any(|entry| entry.controls.contains(&item.id))
                            {
                                continue;
                            }
                            let Some([x, y, w, h]) = metrics.rect(item.id, page.id) else {
                                continue;
                            };
                            let (right, bottom) = (x + w, y + h);
                            assert!(x >= 0 && y >= 0 && right <= width && bottom <= height);
                            for &(id, left, top, other_right, other_bottom) in &placed {
                                assert!(
                                    x >= other_right
                                        || right <= left
                                        || y >= other_bottom
                                        || bottom <= top,
                                    "{} overlaps {id} in {} at {width} x {height}",
                                    item.id,
                                    page.title
                                );
                            }
                            placed.push((item.id, x, y, right, bottom));
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn dialog_controls_fit_without_overlap_at_both_layouts() {
        for width in [640, 759, 760, 839, 840, 899, 900, 1000, 1440, 1920] {
            for height in [480, 600, 800] {
                for swiss in [false, true] {
                    for grid in [false, true] {
                        if grid && (!swiss || width < GRID_MIN_WIDTH) {
                            continue;
                        }
                        let mut boxes = Vec::new();
                        for item in MAIN_ITEMS {
                            let Some([x, y, w, h]) =
                                placement(item.id, width, height, swiss, grid, true)
                            else {
                                continue;
                            };
                            assert!(
                                x >= 0
                                    && y >= 0
                                    && w > 0
                                    && h > 0
                                    && x + w <= width
                                    && y + h <= height,
                                "{}",
                                item.id
                            );
                            for &(id, left, top, right, bottom) in &boxes {
                                assert!(
                                    x >= right || x + w <= left || y >= bottom || y + h <= top,
                                    "{} overlaps {id} at {width} × {height} (grid {grid})",
                                    item.id
                                );
                            }
                            boxes.push((item.id, x, y, x + w, y + h));
                        }
                    }
                }
            }
        }
    }
}
