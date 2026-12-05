use std::{slice, str};

use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    INPUT, INPUT_0, INPUT_KEYBOARD, INPUT_MOUSE, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY,
    KEYEVENTF_KEYUP, KEYEVENTF_SCANCODE, KEYEVENTF_UNICODE, MAPVK_VK_TO_VSC, MOUSEEVENTF_ABSOLUTE,
    MOUSEEVENTF_HWHEEL, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEDOWN,
    MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_MOVE, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP,
    MOUSEEVENTF_VIRTUALDESK, MOUSEEVENTF_WHEEL, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, MOUSEINPUT,
    MapVirtualKeyW, SendInput, VK_APPS, VK_DELETE, VK_DIVIDE, VK_DOWN, VK_END, VK_HOME, VK_INSERT,
    VK_LEFT, VK_LWIN, VK_NEXT, VK_PAUSE, VK_PRIOR, VK_RCONTROL, VK_RIGHT, VK_RMENU, VK_RWIN, VK_UP,
};

use crate::{input_queue::MAX_TEXT_BYTES, win32_desktop::Binding};

const NON_NORMALIZED: u8 = 1; // SS_KBE_FLAG_NON_NORMALIZED
const DESKTOP_SCALE: f32 = 65535.0;
const MAX_TEXT_EVENTS: usize = 2 * MAX_TEXT_BYTES;

// GameStream's canonical US English layout (00000409).
const SCANCODES: [u8; 256] = [
    0, 0, 0, 70, 0, 0, 0, 0, 14, 15, 0, 0, 76, 28, 0, 0, 42, 29, 56, 0, 58, 0, 0, 0, 0, 0, 0, 1, 0,
    0, 0, 0, 57, 73, 81, 79, 71, 75, 72, 77, 80, 0, 0, 0, 84, 82, 83, 99, 11, 2, 3, 4, 5, 6, 7, 8,
    9, 10, 0, 0, 0, 0, 0, 0, 0, 30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16,
    19, 31, 20, 22, 47, 17, 45, 21, 44, 91, 92, 93, 0, 95, 82, 79, 80, 81, 75, 76, 77, 71, 72, 73,
    55, 78, 0, 74, 83, 53, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88, 100, 101, 102, 103, 104,
    105, 106, 107, 108, 109, 110, 118, 0, 0, 0, 0, 0, 0, 0, 0, 69, 70, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 42, 54, 29, 29, 56, 56, 106, 105, 103, 104, 101, 102, 50, 32, 46, 48, 25, 16,
    36, 34, 108, 109, 107, 33, 0, 0, 39, 13, 51, 12, 52, 53, 41, 115, 126, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 26, 43, 27, 40, 0, 0, 0, 86, 0, 0, 0, 0, 0, 0,
    113, 92, 123, 0, 111, 90, 0, 0, 91, 0, 95, 0, 94, 0, 0, 0, 93, 0, 98, 0, 0, 0, 0,
];

fn mouse(flags: u32, dx: i32, dy: i32, data: u32) -> INPUT {
    INPUT {
        r#type: INPUT_MOUSE,
        Anonymous: INPUT_0 {
            mi: MOUSEINPUT {
                dx,
                dy,
                mouseData: data,
                dwFlags: flags,
                ..Default::default()
            },
        },
    }
}

fn absolute_axis(position: f32, offset: i32, span: i32) -> i32 {
    ((position + offset as f32) * (DESKTOP_SCALE / span as f32)).round() as i32
}

fn mouse_button(button: i32, release: bool) -> INPUT {
    let (down, up, data) = match button {
        1 => (MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0),
        2 => (MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0),
        3 => (MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0),
        4 => (MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, 1), // XBUTTON1
        _ => (MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, 2), // XBUTTON2
    };
    mouse(if release { up } else { down }, 0, 0, data)
}

fn keyboard(vk: u16, scan: u16, flags: u32) -> INPUT {
    INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 {
            ki: KEYBDINPUT {
                wVk: vk,
                wScan: scan,
                dwFlags: flags,
                ..Default::default()
            },
        },
    }
}

fn key_event(
    vk: u16,
    release: bool,
    flags: u8,
    always_scan: bool,
    layout_scan: impl FnOnce(u32) -> u32,
) -> INPUT {
    let scan = if flags & NON_NORMALIZED == 0 {
        u16::from(SCANCODES[usize::from(vk & 0xff)])
    } else if always_scan && !matches!(vk, VK_LWIN | VK_RWIN | VK_PAUSE) {
        layout_scan(u32::from(vk)) as u16
    } else {
        0
    };
    let (vk_field, mut win_flags) = if scan != 0 {
        (0, KEYEVENTF_SCANCODE)
    } else {
        (vk, 0)
    };
    if matches!(
        vk,
        VK_LWIN
            | VK_RWIN
            | VK_RMENU
            | VK_RCONTROL
            | VK_INSERT
            | VK_DELETE
            | VK_HOME
            | VK_END
            | VK_PRIOR
            | VK_NEXT
            | VK_UP
            | VK_DOWN
            | VK_LEFT
            | VK_RIGHT
            | VK_DIVIDE
            | VK_APPS
    ) {
        win_flags |= KEYEVENTF_EXTENDEDKEY;
    }
    if release {
        win_flags |= KEYEVENTF_KEYUP;
    }
    keyboard(vk_field, scan, win_flags)
}

fn text_events<'a>(data: &[u8], events: &'a mut [INPUT; MAX_TEXT_EVENTS]) -> Option<&'a [INPUT]> {
    let text = str::from_utf8(data).ok()?;
    let mut count = 0;
    for (i, unit) in text.encode_utf16().enumerate() {
        events[i] = keyboard(0, unit, KEYEVENTF_UNICODE);
        count += 1;
    }
    // Preserve the legacy ordering of all presses followed by all releases.
    for i in 0..count {
        let unit = unsafe { events[i].Anonymous.ki.wScan };
        events[count + i] = keyboard(0, unit, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
    }
    Some(&events[..2 * count])
}

fn send_or_retry(
    events: &[INPUT],
    mut send: impl FnMut(&[INPUT]) -> usize,
    sync: impl FnOnce() -> bool,
) -> bool {
    let sent = send(events);
    let remaining = &events[sent..];
    remaining.is_empty() || (sync() && send(remaining) == remaining.len())
}

fn send_windows(events: &[INPUT], desktop: &mut Binding) -> bool {
    events.is_empty()
        || send_or_retry(
            events,
            |batch| unsafe {
                SendInput(
                    batch.len() as u32,
                    batch.as_ptr(),
                    size_of::<INPUT>() as i32,
                ) as usize
            },
            || desktop.synchronize(),
        )
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_mouse_absolute(
    x: f32,
    y: f32,
    offset_x: i32,
    offset_y: i32,
    width: i32,
    height: i32,
    desktop: &mut Binding,
) -> bool {
    if width <= 0 || height <= 0 {
        return false;
    }
    let event = mouse(
        MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
        absolute_axis(x, offset_x, width),
        absolute_axis(y, offset_y, height),
        0,
    );
    send_windows(&[event], desktop)
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_mouse_relative(dx: i32, dy: i32, desktop: &mut Binding) -> bool {
    send_windows(&[mouse(MOUSEEVENTF_MOVE, dx, dy, 0)], desktop)
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_mouse_button(button: i32, release: bool, desktop: &mut Binding) -> bool {
    send_windows(&[mouse_button(button, release)], desktop)
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_mouse_scroll(
    distance: i32,
    horizontal: bool,
    desktop: &mut Binding,
) -> bool {
    let flags = if horizontal {
        MOUSEEVENTF_HWHEEL
    } else {
        MOUSEEVENTF_WHEEL
    };
    send_windows(&[mouse(flags, 0, 0, distance as u32)], desktop)
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_key(
    vk: u16,
    release: bool,
    flags: u8,
    always_scan: bool,
    desktop: &mut Binding,
) -> bool {
    let event = key_event(vk, release, flags, always_scan, |key| unsafe {
        MapVirtualKeyW(key, MAPVK_VK_TO_VSC)
    });
    send_windows(&[event], desktop)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_text(
    data: *const u8,
    length: usize,
    desktop: &mut Binding,
) -> bool {
    if data.is_null() || length > MAX_TEXT_BYTES {
        return false;
    }
    let data = unsafe { slice::from_raw_parts(data, length) };
    let mut events = [INPUT::default(); MAX_TEXT_EVENTS];
    text_events(data, &mut events).is_none_or(|events| send_windows(events, desktop))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn matches_all_legacy_scan_codes_and_keeps_extended_key_flags() {
        let baseline = include_str!("../../../server/src/platform/windows/keylayout.h");
        let baseline = baseline
            .lines()
            .filter_map(|line| line.trim().split_once(", /* 0x")?.0.parse::<u8>().ok())
            .collect::<Vec<_>>();
        assert_eq!(SCANCODES.as_slice(), baseline);

        let right_control = key_event(VK_RCONTROL, true, 0, false, |_| unreachable!());
        let key = unsafe { right_control.Anonymous.ki };
        assert_eq!((key.wVk, key.wScan), (0, 29));
        assert_eq!(
            key.dwFlags,
            KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY
        );

        let windows_key = key_event(VK_LWIN, false, NON_NORMALIZED, true, |_| unreachable!());
        let key = unsafe { windows_key.Anonymous.ki };
        assert_eq!(
            (key.wVk, key.wScan, key.dwFlags),
            (VK_LWIN, 0, KEYEVENTF_EXTENDEDKEY)
        );

        let layout_key = key_event(0x41, false, NON_NORMALIZED, true, |vk| {
            assert_eq!(vk, 0x41);
            16
        });
        let key = unsafe { layout_key.Anonymous.ki };
        assert_eq!(
            (key.wVk, key.wScan, key.dwFlags),
            (0, 16, KEYEVENTF_SCANCODE)
        );
    }

    #[test]
    fn normalizes_second_monitor_coordinates_and_preserves_mouse_button() {
        assert_eq!(absolute_axis(640.0, 1920, 3840), 43690);
        assert_eq!(absolute_axis(540.0, 0, 1080), 32768);
        let event = mouse_button(4, true);
        let mouse = unsafe { event.Anonymous.mi };
        assert_eq!(
            (event.r#type, mouse.mouseData, mouse.dwFlags),
            (INPUT_MOUSE, 1, MOUSEEVENTF_XUP)
        );
    }

    #[test]
    fn retries_only_unsent_text_events_and_keeps_surrogate_pairs() {
        let mut events = [INPUT::default(); MAX_TEXT_EVENTS];
        assert!(text_events(&[0xff], &mut events).is_none());
        let events = text_events("Я🖊".as_bytes(), &mut events).unwrap();
        let keys = |batch: &[INPUT]| {
            batch
                .iter()
                .map(|event| {
                    let key = unsafe { event.Anonymous.ki };
                    (key.wScan, key.dwFlags)
                })
                .collect::<Vec<_>>()
        };
        let code_units = "Я🖊".encode_utf16().collect::<Vec<_>>();
        assert_eq!(events.len(), 6);
        for (i, unit) in code_units.into_iter().enumerate() {
            assert_eq!(keys(&events[i..=i]), [(unit, KEYEVENTF_UNICODE)]);
            assert_eq!(
                keys(&events[i + 3..=i + 3]),
                [(unit, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP)]
            );
        }
        let mut sent = Vec::new();
        assert!(send_or_retry(
            events,
            |batch| {
                sent.push(keys(batch));
                if sent.len() == 1 { 2 } else { batch.len() }
            },
            || true
        ));
        assert_eq!(sent, [keys(events), keys(&events[2..])]);
    }
}
