use std::mem::size_of_val;

use windows_sys::Win32::{
    Foundation::GENERIC_ALL,
    System::{
        StationsAndDesktops::{
            CloseDesktop, DESKTOP_READOBJECTS, GetProcessWindowStation, GetThreadDesktop,
            GetUserObjectInformationW, HDESK, OpenInputDesktop, SetThreadDesktop, UOI_NAME,
        },
        Threading::GetCurrentThreadId,
    },
};

struct OwnedDesktop(HDESK);

impl Drop for OwnedDesktop {
    fn drop(&mut self) {
        unsafe { CloseDesktop(self.0) };
    }
}

fn thread_desktop() -> HDESK {
    unsafe { GetThreadDesktop(GetCurrentThreadId()) }
}

fn name(desktop: HDESK, buffer: &mut [u16; 256]) -> Option<&[u16]> {
    let mut bytes = 0;
    let found = unsafe {
        GetUserObjectInformationW(
            desktop,
            UOI_NAME,
            buffer.as_mut_ptr().cast(),
            size_of_val(buffer) as u32,
            &mut bytes,
        )
    };
    if found == 0 {
        return None;
    }
    let end = buffer.iter().position(|&unit| unit == 0)?;
    (end > 0).then_some(&buffer[..end])
}

fn same_desktop(left: HDESK, right: HDESK) -> bool {
    if left == right {
        return true;
    }
    // Both handles are in the process window station. OpenInputDesktop can
    // return a distinct handle even when the thread is already on that desktop.
    let mut left_buffer = [0; 256];
    let mut right_buffer = [0; 256];
    name(left, &mut left_buffer)
        .zip(name(right, &mut right_buffer))
        .is_some_and(|(left, right)| left == right)
}

#[derive(PartialEq, Eq)]
pub(super) struct VisibleDesktop {
    station: usize,
    name: Box<[u16]>,
}

pub(super) fn visible_desktop() -> Option<VisibleDesktop> {
    let station = unsafe { GetProcessWindowStation() };
    let current = thread_desktop();
    if station.is_null() || current.is_null() {
        return None;
    }
    let input = unsafe { OpenInputDesktop(0, 0, DESKTOP_READOBJECTS) };
    if input.is_null() {
        return None;
    }
    let input = OwnedDesktop(input);
    if !same_desktop(current, input.0) {
        return None;
    }
    Some(VisibleDesktop {
        station: station as usize,
        name: name(current, &mut [0; 256])?.into(),
    })
}

#[derive(Default)]
pub(super) struct Binding {
    current: Option<OwnedDesktop>,
    original: HDESK,
}

impl Binding {
    pub(super) fn synchronize(&mut self) -> bool {
        let input = unsafe { OpenInputDesktop(0, 0, GENERIC_ALL) };
        if input.is_null() {
            return false;
        }

        let input = OwnedDesktop(input);
        let previous = thread_desktop();
        if same_desktop(previous, input.0) || unsafe { SetThreadDesktop(input.0) } == 0 {
            return false;
        }

        if self.current.is_none() {
            self.original = previous;
        }
        // The previous owned handle can only be closed after a successful switch.
        self.current = Some(input);
        true
    }
}

impl Drop for Binding {
    fn drop(&mut self) {
        if let Some(current) = &self.current
            && thread_desktop() == current.0
            && !self.original.is_null()
        {
            unsafe { SetThreadDesktop(self.original) };
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_desktop_create() -> *mut Binding {
    Box::into_raw(Box::new(Binding::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_desktop_free(binding: *mut Binding) {
    if !binding.is_null() {
        // The native owner is destroyed after its input worker has stopped.
        drop(unsafe { Box::from_raw(binding) });
    }
}

#[cfg(test)]
mod tests {
    use std::{process, ptr::null_mut, thread};
    use windows_sys::Win32::System::StationsAndDesktops::CreateDesktopW;

    use super::*;

    #[test]
    #[ignore = "requires an interactive Windows window station"]
    fn input_worker_joins_the_visible_desktop_and_restores_its_original_binding() {
        thread::spawn(|| {
            let previous = thread_desktop();
            let private_name: Vec<u16> = format!("BeamDesktopTest-{}", process::id())
                .encode_utf16()
                .chain([0])
                .collect();
            let private = OwnedDesktop(unsafe {
                CreateDesktopW(
                    private_name.as_ptr(),
                    null_mut(),
                    null_mut(),
                    0,
                    GENERIC_ALL,
                    null_mut(),
                )
            });
            assert!(!private.0.is_null());
            assert_ne!(unsafe { SetThreadDesktop(private.0) }, 0);
            {
                let mut binding = Binding::default();
                assert!(binding.synchronize());
                assert!(same_desktop(thread_desktop(), previous));
                assert!(!binding.synchronize());
            }
            assert_eq!(thread_desktop(), private.0);
            assert_ne!(unsafe { SetThreadDesktop(previous) }, 0);
        })
        .join()
        .unwrap();
    }
}
