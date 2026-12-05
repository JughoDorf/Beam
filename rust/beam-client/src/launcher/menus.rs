use std::{
    cell::{Cell, RefCell},
    mem::size_of,
};

use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DeleteObject, HBRUSH},
    UI::{
        Controls::{DRAWITEMSTRUCT, MEASUREITEMSTRUCT},
        WindowsAndMessaging::*,
    },
};

use super::{layout, theme};

pub struct Menu {
    handle: HMENU,
    brush: HBRUSH,
    rows: RefCell<Vec<Box<Row>>>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Role {
    Action,
    Heading,
    Separator,
}

pub struct Row {
    pub label: String,
    pub role: Role,
    pub checked: bool,
    pub dpi: Cell<i32>,
}

impl Menu {
    pub fn new() -> Option<Self> {
        let handle = unsafe { CreatePopupMenu() };
        if handle.is_null() {
            return None;
        }
        let brush = theme::menu_brush();
        let info = MENUINFO {
            cbSize: size_of::<MENUINFO>() as u32,
            fMask: MIM_BACKGROUND,
            hbrBack: brush,
            ..Default::default()
        };
        unsafe { SetMenuInfo(handle, &info) };
        Some(Self {
            handle,
            brush,
            rows: RefCell::new(Vec::new()),
        })
    }

    fn append(&self, id: u32, label: &str, checked: bool, role: Role) {
        let row = Box::new(Row {
            label: label.to_owned(),
            role,
            checked,
            dpi: Cell::new(96),
        });
        let data = (&*row as *const Row).cast::<u16>();
        let flag = if role == Role::Action {
            MF_OWNERDRAW
        } else {
            MF_OWNERDRAW | MF_GRAYED
        };
        if unsafe { AppendMenuW(self.handle, flag, id as usize, data) } != 0 {
            self.rows.borrow_mut().push(row);
        }
    }

    pub fn item(&self, id: u32, label: &str, checked: bool) {
        self.append(id, label, checked, Role::Action);
    }

    pub fn heading(&self, label: &str) {
        self.append(0, label, false, Role::Heading);
    }

    pub fn separator(&self) {
        self.append(0, "", false, Role::Separator);
    }

    pub fn show(&self, window: HWND, anchor: RECT) -> u32 {
        let dpi = layout::dpi(window);
        for entry in self.rows.borrow().iter() {
            entry.dpi.set(dpi);
        }
        let params = TPMPARAMS {
            cbSize: size_of::<TPMPARAMS>() as u32,
            rcExclude: anchor,
        };
        unsafe {
            TrackPopupMenuEx(
                self.handle,
                TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_WORKAREA,
                anchor.right,
                anchor.bottom + layout::scale(6, dpi),
                window,
                &params,
            ) as u32
        }
    }
}

pub fn measure(window: HWND, item: &mut MEASUREITEMSTRUCT) -> Option<isize> {
    let row = unsafe { (item.itemData as *const Row).as_ref() }?;
    theme::measure_menu(window, item, row);
    Some(1)
}

pub fn paint(item: &DRAWITEMSTRUCT) -> Option<isize> {
    let row = unsafe { (item.itemData as *const Row).as_ref() }?;
    theme::paint_menu(item, row);
    Some(1)
}

impl Drop for Menu {
    fn drop(&mut self) {
        unsafe {
            DestroyMenu(self.handle);
            if !self.brush.is_null() {
                DeleteObject(self.brush);
            }
        }
    }
}
