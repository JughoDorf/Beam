use std::{ffi::c_void, slice};

use crate::server_info::Text;

const PHYSICAL: u32 = 0;
const FOR_USER: u32 = 1;
const BY_APP: u32 = 2;
const BY_CAPTURE: u32 = 3;
const VIRTUAL: u32 = 4;

const VIRTUAL_ID: &[u8] = b"beam:virtual";

#[repr(C)]
struct Device {
    id: Text,
    capture: Text,
    refresh: f64,
    width: i32,
    height: i32,
    x: i32,
    y: i32,
    primary: bool,
}

type ReadAllowedId = unsafe extern "C" fn(*const c_void, usize) -> Text;

#[repr(C)]
struct Access {
    context: *const c_void,
    count: usize,
    read_allowed_id: ReadAllowedId,
    enabled: bool,
    control: bool,
}

impl Access {
    // The view is borrowed from the authenticated user snapshot.
    unsafe fn allows(&self, device_id: &[u8], virtual_screen: bool) -> bool {
        if !self.enabled {
            return false;
        }
        if virtual_screen {
            return self.control;
        }
        self.count == 0
            || (0..self.count).any(|index| {
                let id = unsafe { (self.read_allowed_id)(self.context, index) };
                device_id == unsafe { id.bytes() }
            })
    }
}

#[repr(C)]
#[derive(Default)]
struct Request {
    mode: u32,
    app: i32,
    capture: Text,
    virtual_source: Text,
    access: *const Access,
    virtual_ready: bool,
}

#[repr(C)]
struct Display {
    id: Text,
    capture: Text,
    name: Text,
    app: i32,
    number: i32,
    width: i32,
    height: i32,
    refresh: i32,
    x: i32,
    y: i32,
    primary: bool,
    virtual_screen: bool,
}

type Visit = unsafe extern "C" fn(*mut c_void, &Display) -> bool;

fn app_id(device_id: &[u8]) -> i32 {
    let mut hash = 2166136261_u32;
    for &byte in device_id {
        hash = (hash ^ u32::from(byte)).wrapping_mul(16777619);
    }
    ((hash & 0x7fff_ffff) as i32).max(1)
}

impl Display {
    fn virtual_display(device: Option<&Device>) -> Self {
        let id = Text::view(VIRTUAL_ID);
        Self {
            id,
            capture: device.map_or(id, |device| device.capture),
            name: Text::view("Виртуальный экран".as_bytes()),
            app: app_id(VIRTUAL_ID),
            number: 0,
            width: device.map_or(0, |device| device.width),
            height: device.map_or(0, |device| device.height),
            refresh: 0,
            x: device.map_or(0, |device| device.x),
            y: device.map_or(0, |device| device.y),
            primary: false,
            virtual_screen: true,
        }
    }
}

/// The device array and string views outlive the call. The visitor may copy
/// each record synchronously and returns false if it cannot accept it.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_catalogue(
    devices: *const Device,
    count: usize,
    request: &Request,
    context: *mut c_void,
    visit: Visit,
) -> bool {
    if request.mode == VIRTUAL {
        return unsafe { visit(context, &Display::virtual_display(None)) };
    }
    let access = match request.mode {
        FOR_USER => {
            let Some(user) = (unsafe { request.access.as_ref() }) else {
                return false;
            };
            if !user.enabled {
                return true;
            }
            Some(user)
        }
        PHYSICAL | BY_APP | BY_CAPTURE => None,
        _ => return false,
    };
    let devices = if count == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(devices, count) }
    };
    let capture = unsafe { request.capture.bytes() };
    let virtual_source =
        (!request.virtual_source.is_missing()).then(|| unsafe { request.virtual_source.bytes() });

    // The active, session-owned virtual output uses its synthetic app identity.
    if request.mode == BY_CAPTURE
        && let Some(source) = virtual_source
        && (capture.is_empty() || capture == VIRTUAL_ID || capture == source)
        && let Some(device) = devices
            .iter()
            .find(|device| unsafe { device.capture.bytes() } == source)
    {
        return unsafe { visit(context, &Display::virtual_display(Some(device))) };
    }

    let mut physical: Vec<_> = devices
        .iter()
        .filter(|device| {
            let name = unsafe { device.capture.bytes() };
            !name.is_empty() && Some(name) != virtual_source
        })
        .collect();
    // Preserve the OS snapshot order for mirrored outputs at the same position.
    physical.sort_by_key(|device| (device.x, device.y));
    for (index, device) in physical.into_iter().enumerate() {
        let id = unsafe { device.id.bytes() };
        let app = app_id(id);
        let include = match request.mode {
            FOR_USER => access.is_some_and(|user| unsafe { user.allows(id, false) }),
            BY_APP => app == request.app,
            BY_CAPTURE => unsafe { device.capture.bytes() == capture },
            _ => true,
        };
        if !include {
            continue;
        }
        let number = index as i32 + 1;
        let name = format!("Экран {number}");
        let display = Display {
            id: device.id,
            capture: device.capture,
            name: Text::view(name.as_bytes()),
            app,
            number,
            width: device.width,
            height: device.height,
            refresh: device.refresh.round() as i32,
            x: device.x,
            y: device.y,
            primary: device.primary,
            virtual_screen: false,
        };
        if !unsafe { visit(context, &display) } {
            return false;
        }
        if matches!(request.mode, BY_APP | BY_CAPTURE) {
            return true;
        }
    }
    let include_virtual = match request.mode {
        FOR_USER => {
            request.virtual_ready
                && access.is_some_and(|user| unsafe { user.allows(VIRTUAL_ID, true) })
        }
        BY_APP => request.app == app_id(VIRTUAL_ID),
        BY_CAPTURE => capture == VIRTUAL_ID,
        _ => false,
    };
    !include_virtual || unsafe { visit(context, &Display::virtual_display(None)) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_app_id(device_id: Text) -> i32 {
    app_id(unsafe { device_id.bytes() })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_display_allowed(
    access: &Access,
    device_id: Text,
    virtual_screen: bool,
) -> bool {
    unsafe { access.allows(device_id.bytes(), virtual_screen) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    #[derive(Debug, PartialEq, Eq)]
    struct Saved {
        id: Vec<u8>,
        capture: Vec<u8>,
        name: String,
        app: i32,
        number: i32,
        position: (i32, i32),
        geometry: (i32, i32, i32),
        primary: bool,
    }

    unsafe extern "C" fn save(context: *mut c_void, display: &Display) -> bool {
        let result = unsafe { &mut *context.cast::<Vec<Saved>>() };
        result.push(Saved {
            id: unsafe { display.id.bytes() }.to_vec(),
            capture: unsafe { display.capture.bytes() }.to_vec(),
            name: unsafe { display.name.read() }.unwrap().to_owned(),
            app: display.app,
            number: display.number,
            position: (display.x, display.y),
            geometry: (display.width, display.height, display.refresh),
            primary: display.primary,
        });
        true
    }

    unsafe extern "C" fn allowed_id(id: *const c_void, _: usize) -> Text {
        *unsafe { &*id.cast::<Text>() }
    }

    fn query(devices: &[Device], request: Request) -> Vec<Saved> {
        let mut result = Vec::<Saved>::new();
        assert!(unsafe {
            beam_display_catalogue(
                devices.as_ptr(),
                devices.len(),
                &request,
                ptr::from_mut(&mut result).cast(),
                save,
            )
        });
        result
    }

    fn device(id: &[u8], capture: &[u8], x: i32, y: i32) -> Device {
        Device {
            id: Text::view(id),
            capture: Text::view(capture),
            width: 1920,
            height: 1080,
            refresh: 59.94,
            x,
            y,
            primary: x == 0 && y == 0,
        }
    }

    #[test]
    fn restricted_catalogue_keeps_legacy_ids_and_global_numbering() {
        let devices = [
            device(b"display-b", b"output-b", 0, 0),
            device(b"display-a", b"output-a", -1920, -1080),
            device(b"active-virtual", b"output-v", -1000, 0),
            device(b"inactive", b"", 2000, 0),
        ];
        let native = query(
            &devices,
            Request {
                virtual_source: Text::view(b"output-v"),
                ..Request::default()
            },
        );
        assert_eq!(native.len(), 2);
        assert_eq!(native[0].app, 1_471_629_803);
        assert_eq!(native[0].position, (-1920, -1080));
        assert_eq!(native[0].geometry, (1920, 1080, 60));
        assert_eq!(native[1].app, 1_488_407_422);
        assert_eq!(native[1].name, "Экран 2");
        assert!(native[1].primary);
        let only = Text::view(b"display-b");
        let mut user = Access {
            context: ptr::from_ref(&only).cast(),
            count: 1,
            read_allowed_id: allowed_id,
            enabled: true,
            control: false,
        };
        let request = |user| Request {
            mode: FOR_USER,
            access: user,
            virtual_ready: true,
            virtual_source: Text::view(b"output-v"),
            ..Request::default()
        };
        assert_eq!(query(&devices, request(&user)), native[1..]);
        user.control = true;
        let catalogue = query(&devices, request(&user));
        assert_eq!(catalogue[0], native[1]);
        assert_eq!(catalogue[1].app, 1_729_102_155);
        assert_eq!(catalogue[1].number, 0);
        user.enabled = false;
        assert!(query(&devices, request(&user)).is_empty());
    }

    #[test]
    fn virtual_lookup_preserves_the_reserved_app_and_native_capture_geometry() {
        let devices = [device(b"active-virtual", b"output-v", 800, 30)];
        for key in [b"".as_slice(), VIRTUAL_ID, b"output-v"] {
            let list = query(
                &devices,
                Request {
                    mode: BY_CAPTURE,
                    capture: Text::view(key),
                    virtual_source: Text::view(b"output-v"),
                    ..Request::default()
                },
            );
            assert_eq!(list.len(), 1);
            assert_eq!(list[0].id, VIRTUAL_ID);
            assert_eq!(list[0].capture, b"output-v");
            assert_eq!(list[0].position, (800, 30));
            assert_eq!(list[0].geometry, (1920, 1080, 0));
        }
        let missing = query(
            &[],
            Request {
                mode: BY_APP,
                app: 1_729_102_155,
                ..Request::default()
            },
        );
        assert_eq!(missing.len(), 1);
        assert_eq!(missing[0].capture, VIRTUAL_ID);
        assert_eq!(missing[0].geometry, (0, 0, 0));
    }
}
