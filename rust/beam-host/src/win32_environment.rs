use std::{cmp::Ordering, ffi::c_void, ptr::null_mut, slice};

use windows_sys::{
    Win32::{
        Foundation::{ERROR_INVALID_PARAMETER, GetLastError, HANDLE},
        Globalization::{CSTR_EQUAL, CSTR_GREATER_THAN, CSTR_LESS_THAN, CompareStringOrdinal},
        System::Environment::{CreateEnvironmentBlock, DestroyEnvironmentBlock},
    },
    w,
};

use crate::server_info::Text;

struct SystemEnvironment(*mut c_void);

impl SystemEnvironment {
    fn for_token(token: HANDLE) -> Result<Self, u32> {
        let mut block = null_mut();
        if unsafe { CreateEnvironmentBlock(&mut block, token, 0) } == 0 {
            return Err(unsafe { GetLastError() });
        }
        Ok(Self(block))
    }

    fn entries(&self) -> impl Iterator<Item = &[u16]> {
        let mut next = self.0.cast::<u16>();
        std::iter::from_fn(move || {
            // Windows provides a sequence of NUL-terminated strings followed
            // by an empty string. The block stays alive through iteration.
            unsafe {
                if *next == 0 {
                    return None;
                }
                let mut len = 0;
                while *next.add(len) != 0 {
                    len += 1;
                }
                let entry = slice::from_raw_parts(next, len);
                next = next.add(len + 1);
                Some(entry)
            }
        })
    }
}

impl Drop for SystemEnvironment {
    fn drop(&mut self) {
        unsafe { DestroyEnvironmentBlock(self.0) };
    }
}

const EQUAL: u16 = b'=' as u16;
const PATH: &[u16] = &[b'P' as u16, b'A' as u16, b'T' as u16, b'H' as u16];

fn name_order(left: &[u16], right: &[u16]) -> Ordering {
    match unsafe {
        CompareStringOrdinal(
            left.as_ptr(),
            left.len() as i32,
            right.as_ptr(),
            right.len() as i32,
            1,
        )
    } {
        CSTR_LESS_THAN => Ordering::Less,
        CSTR_EQUAL => Ordering::Equal,
        CSTR_GREATER_THAN => Ordering::Greater,
        _ => left.cmp(right),
    }
}

fn entry_parts(entry: &[u16]) -> Option<(&[u16], &[u16])> {
    let start = usize::from(entry.first() == Some(&EQUAL));
    let equal = start + entry.get(start..)?.iter().position(|&unit| unit == EQUAL)?;
    (equal > 0).then(|| (&entry[..equal], &entry[equal + 1..]))
}

fn join_paths(first: &[u16], second: &[u16]) -> Vec<u16> {
    if first.is_empty() || first == second {
        return second.to_vec();
    }
    if second.is_empty() {
        return first.to_vec();
    }
    first
        .iter()
        .copied()
        .chain([b';'.into()])
        .chain(second.iter().copied())
        .collect()
}

#[derive(Default)]
struct Variables(Vec<(Vec<u16>, Vec<u16>)>);

impl Variables {
    fn index(&self, name: &[u16]) -> Result<usize, usize> {
        self.0.binary_search_by(|(key, _)| name_order(key, name))
    }

    fn insert(&mut self, name: &[u16], value: Vec<u16>, join_path: bool) {
        match self.index(name) {
            Ok(index) => {
                let entry = &mut self.0[index].1;
                *entry = if join_path && name_order(name, PATH) == Ordering::Equal {
                    join_paths(&value, entry)
                } else {
                    value
                };
            }
            Err(index) => self.0.insert(index, (name.to_vec(), value)),
        }
    }

    fn path(&self) -> Option<&[u16]> {
        self.index(PATH)
            .ok()
            .map(|index| self.0[index].1.as_slice())
    }

    fn build(mut self, profile: impl Iterator<Item = impl AsRef<[u16]>>) -> Environment {
        let mut search = self.path().map(<[u16]>::to_vec);
        for entry in profile {
            if let Some((name, value)) = entry_parts(entry.as_ref()) {
                // Keep the application search order, using the profile PATH
                // as a fallback for programs installed just for that user.
                if name_order(name, PATH) == Ordering::Equal {
                    search = Some(join_paths(search.as_deref().unwrap_or(&[]), value));
                }
                self.insert(name, value.to_vec(), true);
            }
        }
        let size = self
            .0
            .iter()
            .map(|(name, value)| name.len() + value.len() + 2)
            .sum::<usize>();
        let mut block = Vec::with_capacity((size + 1).max(2));
        for (name, value) in self.0 {
            block.extend(name);
            block.push(EQUAL);
            block.extend(value);
            block.push(0);
        }
        if block.is_empty() {
            block.push(0);
        }
        block.push(0);
        Environment { block, search }
    }
}

struct Environment {
    block: Vec<u16>,
    search: Option<Vec<u16>>,
}

type AddVariable = unsafe extern "C" fn(*mut c_void, Text, Text) -> bool;
type Enumerate = unsafe extern "C" fn(*const c_void, *mut c_void, AddVariable) -> bool;

unsafe extern "C" fn add_variable(context: *mut c_void, name: Text, value: Text) -> bool {
    let (name, value) = unsafe { (name.bytes(), value.bytes()) };
    // Boost's narrow environment view can expose a hidden drive entry as an
    // empty name. The Windows profile block handles those entries separately.
    if name.is_empty() {
        return true;
    }
    if name.contains(&0) || value.contains(&0) || name.contains(&b'=') {
        return false;
    }
    let key: Vec<_> = String::from_utf8_lossy(name).encode_utf16().collect();
    let value = String::from_utf8_lossy(value).encode_utf16().collect();
    unsafe { &mut *context.cast::<Variables>() }.insert(&key, value, false);
    true
}

#[repr(C)]
struct Prepared {
    owner: *mut Environment,
    block: *const u16,
    path: *const u16,
    path_len: usize,
}

/// Windows takes a copy at process creation. Until then the caller keeps the
/// returned owner alive and releases it once with beam_win32_free_environment.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_prepare_environment(
    token: HANDLE,
    context: *const c_void,
    enumerate: Enumerate,
    output: &mut Prepared,
) -> u32 {
    let mut variables = Variables::default();
    if !unsafe {
        enumerate(
            context,
            (&mut variables as *mut Variables).cast(),
            add_variable,
        )
    } {
        return ERROR_INVALID_PARAMETER;
    }
    let profile = match SystemEnvironment::for_token(token) {
        Ok(profile) => profile,
        Err(code) => return code,
    };
    let owner = Box::new(variables.build(profile.entries()));
    output.block = owner.block.as_ptr();
    (output.path, output.path_len) =
        owner
            .search
            .as_deref()
            .map_or((std::ptr::null(), 0), |path| {
                // Even a configured empty PATH differs from an absent PATH.
                (
                    if path.is_empty() {
                        w!("")
                    } else {
                        path.as_ptr()
                    },
                    path.len(),
                )
            });
    output.owner = Box::into_raw(owner);
    0
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_free_environment(owner: *mut Environment) {
    if !owner.is_null() {
        drop(unsafe { Box::from_raw(owner) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wide(text: &str) -> Vec<u16> {
        text.encode_utf16().collect()
    }

    #[test]
    fn profiles_override_names_case_insensitively_and_keep_unicode_and_drive_paths() {
        let mut variables = Variables::default();
        variables.insert(&wide("Path"), wide(r"C:\Приложения"), false);
        variables.insert(&wide("PROFILE"), wide("application default"), false);
        variables.insert(&wide("empty"), Vec::new(), false);
        let result = variables.build(
            [r"=D:=D:\Работа", r"PATH=D:\Profile", "profile=🔧=значение"]
                .into_iter()
                .map(wide),
        );
        assert_eq!(
            String::from_utf16(&result.block).unwrap(),
            "=D:=D:\\Работа\0empty=\0Path=D:\\Profile;C:\\Приложения\0PROFILE=🔧=значение\0\0"
        );
        assert_eq!(result.search.unwrap(), wide(r"C:\Приложения;D:\Profile"));
    }

    #[test]
    fn empty_blocks_have_two_terminators_and_large_values_stay_intact() {
        let empty = Variables::default().build(std::iter::empty::<Vec<u16>>());
        assert_eq!(empty.block, [0, 0]);
        let mut variables = Variables::default();
        let value = "ы".repeat(32_760);
        variables.insert(&wide("LARGE"), wide(&value), false);
        let large = variables.build(std::iter::empty::<Vec<u16>>());
        assert_eq!(large.block, wide(&format!("LARGE={value}\0\0")));
    }
}
