use std::{collections::BTreeMap, ffi::c_void, slice, sync::Mutex};

static ACTIVE: Mutex<BTreeMap<usize, Vec<u8>>> = Mutex::new(BTreeMap::new());

#[unsafe(no_mangle)]
extern "C" fn beam_session_permissions(
    account: u32,
    desktop_and_clipboard: u32,
    gamepad: u32,
    view_only: bool,
    block_gamepad: bool,
) -> u32 {
    let excluded = (if view_only { desktop_and_clipboard } else { 0 })
        | (if block_gamepad { gamepad } else { 0 });
    account & !excluded
}

#[unsafe(no_mangle)]
extern "C" fn beam_session_notify(
    client_enabled: bool,
    event_enabled: bool,
    silent: bool,
    assigned_user: bool,
    auxiliary: bool,
) -> bool {
    !auxiliary && !silent && (assigned_user || (client_enabled && event_enabled))
}

/// Called with a session's stable native address and a borrowed label.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_session_register(session: usize, label: *const u8, length: usize) {
    let bytes = if length == 0 {
        Vec::new()
    } else {
        // The caller keeps the label alive for the duration of this call.
        unsafe { slice::from_raw_parts(label, length) }.to_vec()
    };
    ACTIVE
        .lock()
        .expect("active Beam sessions")
        .insert(session, bytes);
}

#[unsafe(no_mangle)]
extern "C" fn beam_session_unregister(session: usize) -> bool {
    ACTIVE
        .lock()
        .expect("active Beam sessions")
        .remove(&session)
        .is_some()
}

type Visit = unsafe extern "C" fn(*mut c_void, *const u8, usize);

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_session_labels(context: *mut c_void, visit: Visit) {
    let labels: Vec<_> = ACTIVE
        .lock()
        .expect("active Beam sessions")
        .values()
        .cloned()
        .collect();
    for label in labels {
        // The callback copies the label and does not unwind across the ABI.
        unsafe { visit(context, label.as_ptr(), label.len()) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn never_inherits_desktop_input_from_gamepad() {
        const DESKTOP: u32 = 0x60;
        const GAMEPAD: u32 = 0x80;
        const VIEW: u32 = 1;
        let account = VIEW | DESKTOP | GAMEPAD;
        assert_eq!(
            beam_session_permissions(account, DESKTOP, GAMEPAD, true, false),
            VIEW | GAMEPAD
        );
        assert_eq!(
            beam_session_permissions(account, DESKTOP, GAMEPAD, false, true),
            VIEW | DESKTOP
        );
        assert_eq!(
            beam_session_permissions(account, DESKTOP, GAMEPAD, true, true),
            VIEW
        );
        assert_eq!(
            beam_session_permissions(VIEW | GAMEPAD, DESKTOP, GAMEPAD, false, false),
            VIEW | GAMEPAD
        );
    }

    #[test]
    fn suppresses_auxiliary_and_silent_session_notifications() {
        assert!(beam_session_notify(false, false, false, true, false));
        assert!(!beam_session_notify(true, true, true, true, false));
        assert!(!beam_session_notify(true, true, false, true, true));
        assert!(!beam_session_notify(true, false, false, false, false));
        assert!(beam_session_notify(true, true, false, false, false));
    }

    #[test]
    fn preserves_session_labels_until_their_own_disconnect() {
        unsafe extern "C" fn collect(context: *mut c_void, label: *const u8, length: usize) {
            let labels = unsafe { &mut *context.cast::<Vec<Vec<u8>>>() };
            labels.push(unsafe { slice::from_raw_parts(label, length) }.to_vec());
        }
        let first = "Пользователь".as_bytes();
        let second = b"Moonlight";
        unsafe {
            beam_session_register(1, first.as_ptr(), first.len());
            beam_session_register(2, second.as_ptr(), second.len());
        }
        let mut labels = Vec::<Vec<u8>>::new();
        unsafe { beam_session_labels((&mut labels as *mut Vec<Vec<u8>>).cast(), collect) };
        assert_eq!(labels, [first.to_vec(), second.to_vec()]);
        assert!(beam_session_unregister(1));
        assert!(!beam_session_unregister(1));
        labels.clear();
        unsafe { beam_session_labels((&mut labels as *mut Vec<Vec<u8>>).cast(), collect) };
        assert_eq!(labels, [second.to_vec()]);
        assert!(beam_session_unregister(2));
    }
}
